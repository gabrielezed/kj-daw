#include <kj/wave_export.hpp>
#include <kj/atomic_file.hpp>

#include "production_render.hpp"

#include <kj/listening.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <set>

namespace kj {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t wave_buffer_bytes = 64 * 1024;
constexpr std::uint64_t export_asset_bytes = 256 * 1024 * 1024;

unsigned sample_bytes(WaveSamples samples) {
    return samples == WaveSamples::pcm16 ? 2 : samples == WaveSamples::pcm24 ? 3 : 4;
}

std::size_t header_bytes(WaveSamples samples) { return samples == WaveSamples::float32 ? 58 : 44; }

std::uint64_t wave_data_bytes(WaveSamples samples, unsigned channels, std::uint64_t frames) {
    const auto stride = channels * sample_bytes(samples);
    // The RIFF size also counts a pad byte after an odd data length, which only mono 24-bit could have.
    if (frames > (std::numeric_limits<std::uint32_t>::max() - header_bytes(samples)) / stride)
        throw Error(ErrorCode::limit, "WAV export exceeds the RIFF size limit. Choose a lower rate, fewer bits or a shorter range.");
    return frames * stride;
}

std::vector<char> wave_header(WaveSamples samples, unsigned rate, unsigned channels, std::uint64_t data_bytes) {
    std::vector<char> header;
    header.reserve(header_bytes(samples));
    const auto tag = [&](std::string_view value) { header.insert(header.end(), value.begin(), value.end()); };
    const auto little = [&](std::uint64_t value, unsigned count) {
        for (unsigned index = 0; index < count; ++index)
            header.push_back(static_cast<char>((value >> (index * 8)) & 0xff));
    };
    const auto width = sample_bytes(samples);
    const bool floating = samples == WaveSamples::float32;
    tag("RIFF");
    little(header_bytes(samples) - 8 + data_bytes, 4);
    tag("WAVEfmt ");
    little(floating ? 18 : 16, 4);
    little(floating ? 3 : 1, 2);
    little(channels, 2);
    little(rate, 4);
    little(std::uint64_t{rate} * channels * width, 4);
    little(channels * width, 2);
    little(width * 8, 2);
    if (floating) {
        // Formats other than PCM carry an extension size and a frame count.
        little(0, 2);
        tag("fact");
        little(4, 4);
        little(data_bytes / (channels * width), 4);
    }
    tag("data");
    little(data_bytes, 4);
    return header;
}

// Triangular dither from a fixed seed, so the same settings always give the same file.
class Dither {
public:
    double next() noexcept { return uniform() - uniform(); }

private:
    std::uint64_t state_{0x9e3779b97f4a7c15ULL};
    double uniform() noexcept {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 7;
        state_ ^= state_ << 17;
        return static_cast<double>(state_ >> 11) * 0x1.0p-53;
    }
};

class WaveWriter {
public:
    WaveWriter(const OutputDestination& destination, bool replace, WaveSamples samples, unsigned rate, unsigned channels,
               std::uint64_t frames, std::size_t flush_bytes = wave_buffer_bytes)
        : samples_(samples), rate_(rate), channels_(channels), expected_(wave_data_bytes(samples, channels, frames)),
          header_(wave_header(samples, rate, channels, expected_)),
          file_(destination, replace, expected_ + header_.size()), flush_bytes_(flush_bytes) {
        write(header_);
    }

    void append(std::span<const std::int16_t> pcm, std::stop_token stop) {
        reserve(pcm.size(), 2);
        for (const auto sample : pcm) put(static_cast<std::uint16_t>(sample), 2, stop);
    }

    // Integer formats use the symmetric full scale of PCM16 playback and clamp after dither.
    void append(std::span<const float> left, std::span<const float> right, Dither* dither, std::stop_token stop) {
        const auto width = sample_bytes(samples_);
        reserve(left.size() * 2, width);
        const auto scale = samples_ == WaveSamples::pcm16 ? 32767.0 : 8388607.0;
        const auto encode = [&](float sample) {
            if (samples_ == WaveSamples::float32) return put(std::bit_cast<std::uint32_t>(sample), 4, stop);
            if (samples_ == WaveSamples::pcm16 && !dither)
                return put(static_cast<std::uint16_t>(quantize_pcm16(sample)), 2, stop);
            const auto value = static_cast<double>(sample) * scale + (dither ? dither->next() : 0.0);
            put(static_cast<std::uint32_t>(std::lround(std::clamp(value, -scale, scale))), width, stop);
        };
        for (std::size_t i = 0; i < left.size(); ++i) {
            encode(left[i]);
            encode(right[i]);
        }
    }

    // Keeps only the first frames of what was written, which can be less than announced.
    void shorten(std::uint64_t frames, std::stop_token stop) {
        if (wave_data_bytes(samples_, channels_, frames) > received_) check_received();
        flush(stop);
        expected_ = received_ = wave_data_bytes(samples_, channels_, frames);
        header_ = wave_header(samples_, rate_, channels_, expected_);
        file_.stream().seekp(0);
        write(header_);
        file_.shorten(expected_ + header_.size());
    }

    void publish(std::stop_token stop = {}, const std::function<void()>& boundary = {}) {
        check_received();
        flush(stop);
        const auto& staged = file_.seal();
        {
            std::ifstream input(staged, std::ios::binary);
            std::vector<char> actual(header_.size());
            if (!input.read(actual.data(), static_cast<std::streamsize>(actual.size())) || actual != header_)
                throw Error(ErrorCode::io, "Cannot validate the staged WAV header");
        }
        check_audio_stop(stop);
        file_.publish(boundary);
    }

private:
    WaveSamples samples_;
    unsigned rate_, channels_;
    std::uint64_t expected_, received_{};
    std::vector<char> header_;
    AtomicFile file_;
    std::array<char, wave_buffer_bytes> buffer_;
    std::size_t flush_bytes_;
    std::size_t used_{};

    void check_received() const {
        if (received_ != expected_) throw Error(ErrorCode::io, "Received less audio than the WAV header requires");
    }

    void reserve(std::size_t samples, unsigned width) {
        if (samples > (expected_ - received_) / width)
            throw Error(ErrorCode::io, "Received more audio than the WAV header allows");
        received_ += samples * width;
    }

    void put(std::uint32_t bits, unsigned width, const std::stop_token& stop) {
        for (unsigned index = 0; index < width; ++index) {
            buffer_[used_++] = static_cast<char>((bits >> (index * 8)) & 0xff);
            if (used_ == flush_bytes_) flush(stop);
        }
    }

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
                    plan.processors.capacity() * sizeof(ProcessorTrack);
    for (const auto& track : plan.processors)
        retained += sizeof(ProcessorLane) + track.events.capacity() * sizeof(ProcessorTrack::Event);
    retained += plan.effect_lanes.size() * (sizeof(ProcessorLane) + sizeof(std::shared_ptr<ProcessorLane>));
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

std::string_view wave_samples_name(WaveSamples samples) noexcept {
    return samples == WaveSamples::pcm16 ? "pcm16" : samples == WaveSamples::pcm24 ? "pcm24" : "float32";
}

std::string_view wave_tail_name(WaveTail tail) noexcept {
    return tail == WaveTail::full ? "full" : tail == WaveTail::trim ? "trim" : tail == WaveTail::cut ? "cut" : "auto";
}

WaveSamples parse_wave_samples(std::string_view name) {
    for (const auto samples : {WaveSamples::pcm16, WaveSamples::pcm24, WaveSamples::float32})
        if (name == wave_samples_name(samples)) return samples;
    throw Error(ErrorCode::invalid, "Sample format must be pcm16, pcm24 or float32");
}

WaveTail parse_wave_tail(std::string_view name) {
    for (const auto tail : {WaveTail::automatic, WaveTail::full, WaveTail::trim, WaveTail::cut})
        if (name == wave_tail_name(tail)) return tail;
    throw Error(ErrorCode::invalid, "Tail must be auto, full, trim or cut");
}

void validate_wave_options(const WaveExportOptions& options, bool production_stereo) {
    if (options.dither && options.samples == WaveSamples::float32)
        throw Error(ErrorCode::invalid, "Dither applies to 16-bit and 24-bit files only");
    if (options.silence_db < wave_silence_min_db || options.silence_db > wave_silence_max_db)
        throw Error(ErrorCode::invalid, "The silence threshold must lie between " + std::to_string(wave_silence_min_db) +
                    " and " + std::to_string(wave_silence_max_db) + " dBFS");
    if (!production_stereo && (options.samples != WaveSamples::pcm16 || options.dither || options.tail != WaveTail::automatic || options.solo))
        throw Error(ErrorCode::invalid, "Sample format, dither, tail and Solo options require a stereo render");
}

std::string describe_wave_options(const WaveExportOptions& options) {
    std::string text = options.samples == WaveSamples::pcm16 ? "16-bit PCM" :
                       options.samples == WaveSamples::pcm24 ? "24-bit PCM" : "32-bit float";
    if (options.dither) text += ", dithered";
    if (options.tail == WaveTail::full) text += ", with its full tail";
    if (options.tail == WaveTail::trim) text += ", stops when silent (" + std::to_string(options.silence_db) + " dBFS)";
    if (options.tail == WaveTail::cut) text += ", cut at the end";
    if (options.solo) text += ", only what Solo leaves audible";
    return text;
}

WaveEstimate estimate_wave(const Project& project, const RenderConfig& config, const WaveExportOptions& options) {
    const TempoIndex timing{project.tempos, config.sample_rate};
    const auto extent = playback_extent(project);
    const auto ticks = config.range.value_or(TickRange{{}, extent});
    require_render_extent(ticks, extent);
    const auto frames = timing.frame(ticks.end).value - timing.frame(ticks.start).value;
    return {frames, wave_data_bytes(options.samples, 2, frames) + header_bytes(options.samples),
            options.tail == WaveTail::full || options.tail == WaveTail::trim ||
                (options.tail == WaveTail::automatic && !config.range)};
}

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

WaveExportResult export_wave(const Project& source, const RenderConfig& config, const DeviceCatalog& devices,
                             const WaveDestination& target, bool replace, ExportControl& control,
                             const std::function<void(ExportProgress)>& progress, ExportBuffering buffering,
                             const WaveExportOptions& options) {
    validate_wave_options(options, config.production_stereo);
    std::optional<Project> whole;
    if (!options.solo && any_solo(source)) whole = without_solo(source);
    const auto& project = whole ? *whole : source;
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
        WaveWriter writer(destination, replace, WaveSamples::pcm16, config.sample_rate, 1, frames, buffering.wave_buffer_bytes);
        writer.append(signal.audio.mono, stop);
        notify(ExportStage::finalizing, frames, frames);
        writer.publish(stop, publish);
        return {config.sample_rate, 1, frames, signal.start_frame, signal.scheduled_note_frames,
                signal.over_range_samples, 0, 0, 0, wave_buffer_bytes};
    }
    const auto assets = check_asset_budget(project, stop);
    auto settings = config;
    if (options.tail != WaveTail::automatic) settings.tail = options.tail != WaveTail::cut;
    auto render = prepare_production_render(project, settings, devices, false, stop);
    const auto frames = render.end - render.start;
    const auto stride = std::uint64_t{2} * sample_bytes(options.samples);
    const auto most = (std::numeric_limits<std::uint32_t>::max() - header_bytes(options.samples)) / stride;
    render.ring_end = std::max(render.end, std::min(render.ring_end, render.start + most));
    const auto longest = render.ring_end - render.start;
    WaveWriter writer(destination, replace, options.samples, config.sample_rate, 2, longest, buffering.wave_buffer_bytes);
    notify(ExportStage::rendering, 0, frames);
    WaveExportResult result{config.sample_rate, 2, frames, render.start, render.work, 0, 0,
            render.plan.voices.size() + render.plan.processor_notes, schedule_bytes(render), wave_buffer_bytes,
            sizeof(MixScratch) + playback_block * 2 * (sizeof(float) + sizeof(std::int16_t)),
            assets.decoded, assets.encoded, render.mix.latency, render.plan.effect_tail, false};
    result.options = options;
    std::optional<ListeningStream> listening;
    if (options.measure) {
        const std::array analyzers{&listening_analyzer("loudness")};
        listening.emplace(analyzers, config.sample_rate, 2);
    }
    Dither dither;
    // A trimmed file follows the tail down to its own threshold, another one until 16 bits cannot hold it.
    const auto threshold = std::pow(10.0, (options.tail == WaveTail::trim ? options.silence_db : wave_silence_min_db) / 20.0);
    std::uint64_t completed{}, last_report{}, sounding_end{};
    const auto ringing = [&] {
        return sounding_end && completed - sounding_end < std::uint64_t{config.sample_rate} * wave_ring_silence_seconds;
    };
    std::array<std::int16_t, playback_block * 2> pcm;
    process_production_mix(render, buffering.block_frames, stop, [&](std::span<const float> left, std::span<const float> right) {
        writer.append(left, right, options.dither ? &dither : nullptr, stop);
        for (std::size_t i = 0; i < left.size(); ++i) {
            const double l = std::abs(left[i]), r = std::abs(right[i]);
            result.left_over_range += l > 1.0;
            result.right_over_range += r > 1.0;
            result.left_peak = std::max(result.left_peak, l);
            result.right_peak = std::max(result.right_peak, r);
            if (std::max(l, r) >= threshold) sounding_end = completed + i + 1;
        }
        if (listening) {
            for (std::size_t i = 0; i < left.size(); ++i) {
                pcm[2 * i] = quantize_pcm16(left[i]);
                pcm[2 * i + 1] = quantize_pcm16(right[i]);
            }
            listening->feed(std::span(pcm).first(left.size() * 2));
        }
        completed += left.size();
        if (completed - last_report >= 4096 || completed == frames) {
            notify(ExportStage::rendering, completed, std::max(completed, frames));
            last_report = completed;
        }
    }, {}, ringing);
    notify(ExportStage::finalizing, completed, completed);
    const auto hold = std::uint64_t{config.sample_rate} * wave_trim_hold_ms / 1000;
    // Without a chosen limit of its own the file is never shorter than the declared tails, as before.
    const auto rung = std::max(frames, std::min(completed, sounding_end + hold));
    result.effect_tail_frames += rung - frames;
    result.effect_tail_truncated = (longest > frames || (settings.tail.value_or(!config.range) && render.plan.effect_tail_truncated)) &&
        completed == longest && ringing();
    if (options.tail == WaveTail::trim) {
        // A silent render has no end to find, so it keeps the length of its range.
        const auto kept = std::min(completed, sounding_end ? sounding_end + hold :
                                                             render.plan.timing.frame(render.ticks.end).value - render.start);
        if (kept < longest) writer.shorten(kept, stop);
        result.trimmed_frames = std::max(frames, kept) - kept;
        result.frames = kept;
    } else {
        if (rung < longest) writer.shorten(rung, stop);
        result.frames = rung;
    }
    if (listening) {
        for (const auto& measure : listening->finish({}).whole) {
            if (measure.name == "loudness.integratedLufs") result.loudness_lufs = measure.value;
            // The analyzer hears clamped audio. A float file can peak above full scale.
            if (measure.name == "loudness.truePeakDbtp" && measure.value)
                result.true_peak_dbtp = std::max(*measure.value, 20 * std::log10(std::max(result.left_peak, result.right_peak)));
        }
    }
    writer.publish(stop, publish);
    return result;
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
    WaveWriter writer(destination, true, WaveSamples::pcm16, audio.sample_rate, audio.channels(), audio.frame_count());
    writer.append(samples, {});
    writer.publish();
}

} // namespace kj
