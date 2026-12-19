#include <kj/wave_export.hpp>
#include <kj/atomic_file.hpp>

#include "production_render.hpp"

#include <algorithm>
#include <limits>
#include <set>

namespace kj {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t wave_header_bytes = 44;
constexpr std::size_t wave_buffer_bytes = 64 * 1024;
constexpr std::uint64_t export_asset_bytes = 256 * 1024 * 1024;

using WaveHeader = std::array<char, wave_header_bytes>;

std::uint64_t wave_data_bytes(unsigned channels, std::uint64_t frames) {
    const auto stride = channels * 2;
    if (frames > (std::numeric_limits<std::uint32_t>::max() - 36) / stride)
        throw Error(ErrorCode::limit, "PCM16 export exceeds the RIFF size limit. Choose a lower rate or a shorter range.");
    return frames * stride;
}

WaveHeader wave_header(unsigned rate, unsigned channels, std::uint64_t data_bytes) {
    WaveHeader header{};
    auto next = header.begin();
    const auto tag = [&](std::string_view value) { next = std::ranges::copy(value, next).out; };
    const auto little = [&](std::uint32_t value, unsigned count) {
        for (unsigned index = 0; index < count; ++index)
            *next++ = static_cast<char>((value >> (index * 8)) & 0xff);
    };
    tag("RIFF");
    little(static_cast<std::uint32_t>(36 + data_bytes), 4);
    tag("WAVEfmt ");
    little(16, 4);
    little(1, 2);
    little(channels, 2);
    little(rate, 4);
    little(rate * channels * 2, 4);
    little(channels * 2, 2);
    little(16, 2);
    tag("data");
    little(static_cast<std::uint32_t>(data_bytes), 4);
    return header;
}

class WaveWriter {
public:
    WaveWriter(const OutputDestination& destination, bool replace, unsigned rate, unsigned channels,
               std::uint64_t frames, std::size_t flush_bytes = wave_buffer_bytes)
        : expected_(wave_data_bytes(channels, frames)), header_(wave_header(rate, channels, expected_)),
          file_(destination, replace, expected_ + header_.size()), flush_bytes_(flush_bytes) {
        write(header_);
    }

    void append(std::span<const std::int16_t> pcm, std::stop_token stop) {
        if (pcm.size() > (expected_ - received_) / 2)
            throw Error(ErrorCode::io, "Received more PCM than the WAV header allows");
        received_ += pcm.size() * 2;
        for (const auto sample : pcm) {
            const auto bits = static_cast<std::uint16_t>(sample);
            buffer_[used_++] = static_cast<char>(bits & 0xff);
            buffer_[used_++] = static_cast<char>(bits >> 8);
            if (used_ == flush_bytes_) flush(stop);
        }
    }

    void publish(std::stop_token stop = {}, const std::function<void()>& boundary = {}) {
        if (received_ != expected_) throw Error(ErrorCode::io, "Received less PCM than the WAV header requires");
        flush(stop);
        const auto& staged = file_.seal();
        {
            std::ifstream input(staged, std::ios::binary);
            WaveHeader actual{};
            if (!input.read(actual.data(), actual.size()) || actual != header_)
                throw Error(ErrorCode::io, "Cannot validate the staged PCM16 WAV header");
        }
        check_audio_stop(stop);
        file_.publish(boundary);
    }

private:
    std::uint64_t expected_, received_{};
    WaveHeader header_;
    AtomicFile file_;
    std::array<char, wave_buffer_bytes> buffer_;
    std::size_t flush_bytes_;
    std::size_t used_{};

    void write(std::span<const char> bytes) {
        if (!file_.stream().write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
            throw Error(ErrorCode::io, "WAV write failed. Check free space and destination access.");
    }

    void flush(std::stop_token stop) {
        check_audio_stop(stop);
        if (used_) write(std::span(buffer_).first(used_));
        used_ = 0;
    }
};

void protect_project(const OutputDestination& destination) {
    auto extension = destination.path().extension().u8string();
    for (auto& ch : extension)
        if (ch >= u8'A' && ch <= u8'Z') ch = static_cast<char8_t>(ch + (u8'a' - u8'A'));
    if (extension == u8".kj") throw Error(ErrorCode::invalid, "Select a WAV destination outside project documents");
    if (!destination.exists()) return;
    std::ifstream current(destination.path(), std::ios::binary);
    if (!current) throw Error(ErrorCode::io, "Cannot read the existing export destination");
    std::array<char, 10> signature{};
    if (current.read(signature.data(), signature.size()) &&
        std::string_view(signature.data(), signature.size()) == "KJ-PROJECT")
        throw Error(ErrorCode::invalid, "Export cannot replace a project document");
    if (current.bad()) throw Error(ErrorCode::io, "Cannot inspect the existing export destination");
}

struct AssetBytes { std::uint64_t decoded{}, encoded{}; };

AssetBytes check_asset_budget(const Project& project, std::stop_token stop) {
    std::set<const AudioAssetContent*> seen;
    AssetBytes bytes;
    for (const auto& asset : project.assets) {
        check_audio_stop(stop);
        if (asset.content && seen.insert(asset.content.get()).second) {
            bytes.decoded += asset.content->samples().size_bytes();
            bytes.encoded += asset.content->encoded().size_bytes();
        }
        if (bytes.decoded + bytes.encoded > export_asset_bytes)
            throw Error(ErrorCode::limit, "Export exceeds the 256 MiB project audio resource limit");
    }
    return bytes;
}

std::size_t schedule_bytes(const ProductionRender& render) {
    const auto& plan = render.plan;
    auto retained = plan.boundaries.capacity() * sizeof(MusicalBoundary) +
                    plan.processors.capacity() * sizeof(std::unique_ptr<ProcessorTrack>);
    for (const auto& lane : plan.processors)
        retained += sizeof(ProcessorTrack) + lane->events.capacity() * sizeof(ProcessorTrack::Event);
    retained += plan.effect_lanes.size() * (sizeof(EffectLane) + sizeof(std::unique_ptr<EffectLane>));
    return retained + plan.regions.capacity() * sizeof(PreparedRegion) + plan.voices.capacity() * sizeof(PlaybackVoice) +
           plan.subtree_end.capacity() * sizeof(std::uint64_t) +
           (plan.tracks.capacity() + plan.unavailable.capacity()) * sizeof(TrackId) +
           render.mix.tracks.capacity() * sizeof(StereoLevel) +
           (render.mix.compensation ? [&] {
               std::size_t bytes = 0;
               for (const auto& line : render.mix.compensation->lines) bytes += 2 * line.left.capacity() * sizeof(float);
               return bytes;
           }() : 0);
}

} // namespace

bool ExportControl::cancel() noexcept {
    auto expected = State::active;
    if (!state_.compare_exchange_strong(expected, State::cancelled)) return false;
    stop_.request_stop();
    return true;
}

void ExportControl::begin_publication() {
    auto expected = State::active;
    if (!state_.compare_exchange_strong(expected, State::publishing)) throw AudioCancelled{};
}

const fs::path& WaveDestination::path() const noexcept { return output_->path(); }
bool WaveDestination::exists() const noexcept { return output_->exists(); }

WaveDestination select_wave_destination(const fs::path& path, const fs::path& source_project) {
    OutputDestination destination(path);
    std::error_code ignored;
    if (!source_project.empty() && (fs::weakly_canonical(source_project) == destination.path() ||
        fs::equivalent(source_project, destination.path(), ignored)))
        throw Error(ErrorCode::invalid, "Export requires a separate file from the source project");
    protect_project(destination);
    return WaveDestination{std::make_shared<const OutputDestination>(std::move(destination))};
}

WaveExportResult export_wave(const Project& project, const RenderConfig& config, const DeviceCatalog& devices,
                             const WaveDestination& target, bool replace, ExportControl& control,
                             const std::function<void(ExportProgress)>& progress, ExportBuffering buffering) {
    if (buffering.block_frames == 0 || buffering.block_frames > playback_block ||
        buffering.wave_buffer_bytes < 2 || buffering.wave_buffer_bytes > wave_buffer_bytes ||
        buffering.wave_buffer_bytes % 2 != 0)
        throw Error(ErrorCode::invalid, "Invalid export block or output buffer size");
    static std::atomic_flag active;
    if (active.test_and_set()) throw Error(ErrorCode::conflict, "Another local audio export is running");
    struct Release {
        std::atomic_flag& flag;
        ~Release() { flag.clear(); }
    } release{active};
    const auto stop = control.stop_.get_token();
    const auto notify = [&](ExportStage stage, std::uint64_t completed = 0, std::uint64_t total = 0) {
        if (progress) progress({stage, completed, total});
        check_audio_stop(stop);
    };
    notify(ExportStage::preparing);
    const auto& destination = *target.output_;
    protect_project(destination);
    if (destination.exists() && !replace)
        throw Error(ErrorCode::conflict, "Output exists. Confirm replacement or choose a different name.");
    const auto publish = [&] { control.begin_publication(); };
    if (!config.production_stereo) {
        notify(ExportStage::rendering);
        const auto signal = render_signal(project, config, devices, stop);
        const auto frames = signal.audio.frame_count();
        WaveWriter writer(destination, replace, config.sample_rate, 1, frames, buffering.wave_buffer_bytes);
        writer.append(signal.audio.mono, stop);
        notify(ExportStage::finalizing, frames, frames);
        writer.publish(stop, publish);
        return {config.sample_rate, 1, frames, signal.start_frame, signal.scheduled_note_frames,
                signal.over_range_samples, 0, 0, 0, wave_buffer_bytes};
    }
    const auto assets = check_asset_budget(project, stop);
    const auto render = prepare_production_render(project, config, devices, false, stop);
    const auto frames = render.end - render.start;
    WaveWriter writer(destination, replace, config.sample_rate, 2, frames, buffering.wave_buffer_bytes);
    notify(ExportStage::rendering, 0, frames);
    std::uint64_t completed{}, last_report{};
    const auto levels = process_production_render(render, buffering.block_frames, stop, [&](auto pcm) {
        writer.append(pcm, stop);
        completed += pcm.size() / 2;
        if (completed - last_report >= 4096 || completed == frames) {
            notify(ExportStage::rendering, completed, frames);
            last_report = completed;
        }
    });
    notify(ExportStage::finalizing, frames, frames);
    writer.publish(stop, publish);
    return {config.sample_rate, 2, frames, render.start, render.work, levels.left_over, levels.right_over,
            render.plan.voices.size() + render.plan.processor_notes, schedule_bytes(render), wave_buffer_bytes,
            sizeof(MixScratch) + playback_block * 2 * (sizeof(float) + sizeof(std::int16_t)),
            assets.decoded, assets.encoded, render.mix.latency, render.plan.effect_tail, render.plan.effect_tail_truncated};
}

void save_wave(const fs::path& path, const OfflineAudio& audio) {
    const auto& samples = audio.is_stereo ? audio.stereo : audio.mono;
    if (audio.sample_rate < render_min_rate || audio.sample_rate > render_max_rate ||
        audio.frame_count() > std::uint64_t{audio.sample_rate} * render_max_seconds ||
        samples.size() % audio.channels() != 0 ||
        (audio.is_stereo ? !audio.mono.empty() : !audio.stereo.empty()))
        throw Error(ErrorCode::limit, "Invalid retained wave size or sample rate");
    const OutputDestination destination(path);
    protect_project(destination);
    WaveWriter writer(destination, true, audio.sample_rate, audio.channels(), audio.frame_count());
    writer.append(samples, {});
    writer.publish();
}

} // namespace kj
