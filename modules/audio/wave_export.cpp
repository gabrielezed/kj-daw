#include <kj/wave_export.hpp>

#include "audio_encoder.hpp"
#include "production_render.hpp"
#include "production_wave.hpp"
#include "loop_render.hpp"
#include "wave_writer.hpp"

#include <kj/listening.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <vector>

namespace kj {
namespace {

namespace fs = std::filesystem;

void protect_project(const OutputDestination& destination) {
    auto extension = destination.path().extension().u8string();
    for (auto& ch : extension)
        if (ch >= u8'A' && ch <= u8'Z') ch = static_cast<char8_t>(ch + (u8'a' - u8'A'));
    if (extension == u8".kj") throw Error(ErrorCode::invalid, "Select an export destination outside project documents");
    if (!destination.exists()) return;
    std::ifstream current(destination.path(), std::ios::binary);
    if (!current) throw Error(ErrorCode::io, "Cannot read the existing export destination");
    std::array<char, 10> signature{};
    if (current.read(signature.data(), signature.size()) &&
        std::string_view(signature.data(), signature.size()) == "KJ-PROJECT")
        throw Error(ErrorCode::invalid, "Export cannot replace a project document");
    if (current.bad()) throw Error(ErrorCode::io, "Cannot inspect the existing export destination");
}

} // namespace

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

// An export shares the recordings that the project already holds, so their size is a fact to report, not a limit.
AssetBytes asset_bytes(const Project& project) {
    std::set<const AudioAssetContent*> seen;
    AssetBytes bytes;
    for (const auto& asset : project.assets)
        if (asset.content && seen.insert(asset.content.get()).second) {
            bytes.decoded += asset.content->samples().size_bytes();
            bytes.encoded += asset.metadata.bytes;
        }
    return bytes;
}

std::string_view audio_file_format_name(AudioFileFormat format) noexcept {
    switch (format) {
    case AudioFileFormat::wav: return "wav";
    case AudioFileFormat::flac: return "flac";
    case AudioFileFormat::ogg: return "ogg";
    case AudioFileFormat::mp3: return "mp3";
    }
    return "wav";
}

std::string_view audio_file_extension(AudioFileFormat format) noexcept {
    switch (format) {
    case AudioFileFormat::wav: return ".wav";
    case AudioFileFormat::flac: return ".flac";
    case AudioFileFormat::ogg: return ".ogg";
    case AudioFileFormat::mp3: return ".mp3";
    }
    return ".wav";
}

AudioFileFormat parse_audio_file_format(std::string_view name) {
    for (const auto format : {AudioFileFormat::wav, AudioFileFormat::flac, AudioFileFormat::ogg, AudioFileFormat::mp3})
        if (name == audio_file_format_name(format)) return format;
    throw Error(ErrorCode::invalid, "File format must be wav, flac, ogg or mp3");
}

unsigned vorbis_approx_kbps(int quality) noexcept {
    constexpr std::array<unsigned, 11> table{64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 500};
    return table[static_cast<std::size_t>(std::clamp(quality, vorbis_quality_min, vorbis_quality_max))];
}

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

void validate_wave_options(const WaveExportOptions& options, bool production_stereo,
                           std::optional<unsigned> sample_rate) {
    if (!production_stereo && (options.format != AudioFileFormat::wav || options.quality.has_value() ||
                               options.bitrate_kbps.has_value() || options.samples != WaveSamples::pcm16 ||
                               options.dither || options.tail != WaveTail::automatic || options.solo))
        throw Error(ErrorCode::invalid, "File format, sample format, dither, tail and Solo options require a stereo render");
    if (!production_stereo && (options.mono || options.target_lufs || options.target_peak || options.true_peak_ceiling))
        throw Error(ErrorCode::invalid, "Mono output and level targets require a production render");
    if (options.loop && !production_stereo)
        throw Error(ErrorCode::invalid, "Loop export requires a production render; pass --stereo or --mono");
    if (options.loop && options.format != AudioFileFormat::wav)
        throw Error(ErrorCode::invalid, "Loop export writes WAV files only");
    if (options.loop && options.tail != WaveTail::automatic && options.tail != WaveTail::cut)
        throw Error(ErrorCode::invalid, "Loop export uses the exact range length; use tail auto or cut, not trim or full");
    if (options.target_lufs && options.target_peak)
        throw Error(ErrorCode::invalid, "Choose a loudness target or a peak target, not both");
    const auto valid_level = [](double value) { return std::isfinite(value); };
    if (options.target_lufs && (!valid_level(*options.target_lufs) || *options.target_lufs < wave_target_min_lufs ||
                                *options.target_lufs > wave_target_max_lufs))
        throw Error(ErrorCode::invalid, "Loudness target must lie between " + std::to_string(static_cast<int>(wave_target_min_lufs)) +
                    " and " + std::to_string(static_cast<int>(wave_target_max_lufs)) + " LUFS");
    if (options.target_peak && (!valid_level(*options.target_peak) || *options.target_peak < wave_target_min_db ||
                                *options.target_peak > wave_target_max_db))
        throw Error(ErrorCode::invalid, "Peak target must lie between " + std::to_string(static_cast<int>(wave_target_min_db)) +
                    " and " + std::to_string(static_cast<int>(wave_target_max_db)) + " dBFS");
    if (options.true_peak_ceiling && (!valid_level(*options.true_peak_ceiling) ||
                                     *options.true_peak_ceiling < wave_target_min_db || *options.true_peak_ceiling > wave_target_max_db))
        throw Error(ErrorCode::invalid, "True-peak ceiling must lie between " + std::to_string(static_cast<int>(wave_target_min_db)) +
                    " and " + std::to_string(static_cast<int>(wave_target_max_db)) + " dBTP");
    if (options.silence_db < wave_silence_min_db || options.silence_db > wave_silence_max_db)
        throw Error(ErrorCode::invalid, "The silence threshold must lie between " + std::to_string(wave_silence_min_db) +
                    " and " + std::to_string(wave_silence_max_db) + " dBFS");
    switch (options.format) {
    case AudioFileFormat::wav:
        if (options.dither && options.samples == WaveSamples::float32)
            throw Error(ErrorCode::invalid, "Dither applies to 16-bit and 24-bit WAV and FLAC files only");
        if (options.quality)
            throw Error(ErrorCode::invalid, "Quality applies to OGG Vorbis only (0 to 10)");
        if (options.bitrate_kbps)
            throw Error(ErrorCode::invalid, "Bitrate applies to MP3 only (128, 192, 256 or 320 kbps)");
        break;
    case AudioFileFormat::flac:
        if (options.samples == WaveSamples::float32)
            throw Error(ErrorCode::invalid, "FLAC supports pcm16 and pcm24 only");
        if (options.quality)
            throw Error(ErrorCode::invalid, "Quality applies to OGG Vorbis only (0 to 10)");
        if (options.bitrate_kbps)
            throw Error(ErrorCode::invalid, "Bitrate applies to MP3 only (128, 192, 256 or 320 kbps)");
        break;
    case AudioFileFormat::ogg:
        if (options.samples != WaveSamples::pcm16)
            throw Error(ErrorCode::invalid, "OGG Vorbis ignores sample bit depth; use quality 0 to 10 instead of pcm24 or float32");
        if (options.dither)
            throw Error(ErrorCode::invalid, "Dither applies to 16-bit and 24-bit WAV and FLAC files only");
        if (options.bitrate_kbps)
            throw Error(ErrorCode::invalid, "Bitrate applies to MP3 only (128, 192, 256 or 320 kbps)");
        if (options.quality && (*options.quality < vorbis_quality_min || *options.quality > vorbis_quality_max))
            throw Error(ErrorCode::invalid, "OGG Vorbis quality must lie between " + std::to_string(vorbis_quality_min) +
                        " and " + std::to_string(vorbis_quality_max));
        break;
    case AudioFileFormat::mp3: {
        if (options.samples != WaveSamples::pcm16)
            throw Error(ErrorCode::invalid, "MP3 ignores sample bit depth; use bitrate 128, 192, 256 or 320 kbps");
        if (options.dither)
            throw Error(ErrorCode::invalid, "Dither applies to 16-bit and 24-bit WAV and FLAC files only");
        if (options.quality)
            throw Error(ErrorCode::invalid, "Quality applies to OGG Vorbis only (0 to 10)");
        const auto kbps = options.bitrate_kbps.value_or(mp3_bitrate_default_kbps);
        if (std::ranges::find(mp3_bitrates_kbps, kbps) == mp3_bitrates_kbps.end())
            throw Error(ErrorCode::invalid, "MP3 bitrate must be 128, 192, 256 or 320 kbps");
        if (sample_rate && std::ranges::find(mp3_sample_rates, *sample_rate) == mp3_sample_rates.end())
            throw Error(ErrorCode::invalid, "MP3 supports 44100 and 48000 Hz sample rates only");
    }
        break;
    }
}

std::string describe_wave_options(const WaveExportOptions& options) {
    std::string text;
    if (options.format == AudioFileFormat::ogg) {
        const int q = options.quality.value_or(vorbis_quality_default);
        text = "quality " + std::to_string(q) + " (~" + std::to_string(vorbis_approx_kbps(q)) + " kbps)";
    } else if (options.format == AudioFileFormat::mp3) {
        text = "constant " + std::to_string(options.bitrate_kbps.value_or(mp3_bitrate_default_kbps)) + " kbps";
    } else {
        text = options.samples == WaveSamples::pcm16 ? "16-bit PCM" :
               options.samples == WaveSamples::pcm24 ? "24-bit PCM" : "32-bit float";
        if (options.dither) text += ", dithered";
    }
    if (options.tail == WaveTail::full) text += ", with its full tail";
    if (options.tail == WaveTail::trim) text += ", stops when silent (" + std::to_string(options.silence_db) + " dBFS)";
    if (options.tail == WaveTail::cut) text += ", cut at the end";
    if (options.mono) text += ", mono (L+R)/2";
    if (options.target_lufs) text += ", target " + std::to_string(*options.target_lufs) + " LUFS";
    if (options.target_peak) text += ", target " + std::to_string(*options.target_peak) + " dBFS peak";
    if (const auto ceiling = effective_true_peak_ceiling(options))
        text += ", true peak at most " + std::to_string(*ceiling) + " dBTP";
    if (options.loop) text += ", loop";
    if (options.solo) text += ", only what Solo leaves audible";
    return text;
}

WaveEstimate estimate_wave(const Project& project, const RenderConfig& config, const WaveExportOptions& options) {
    validate_wave_options(options, true, config.sample_rate);
    if (options.loop && !config.range)
        throw Error(ErrorCode::invalid, "Loop export requires a range or section");
    const TempoIndex timing{project.tempos, config.sample_rate};
    const auto extent = playback_extent(project);
    const auto ticks = config.range.value_or(TickRange{{}, extent});
    if (config.range) require_render_extent(ticks, project, config.extent);
    else require_render_extent(ticks, extent);
    const auto frames = timing.frame(ticks.end).value - timing.frame(ticks.start).value;
    return {frames, estimated_file_bytes(options, config.sample_rate, frames),
            options.tail == WaveTail::full || options.tail == WaveTail::trim ||
                (options.tail == WaveTail::automatic && !config.range),
            options.format != AudioFileFormat::wav};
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

WaveExportResult write_production_wave(const Project& source, const RenderConfig& config, const DeviceCatalog& devices,
                                       const WaveExportOptions& options, ExportBuffering buffering, std::stop_token stop,
                                       const std::function<void(ExportStage, std::uint64_t, std::uint64_t)>& notify,
                                       const std::function<StagedFile&(std::uint64_t bytes)>& open,
                                       double gain_db, bool measure_only) {
    std::optional<Project> whole;
    if (!options.solo && any_solo(source)) whole = without_solo(source);
    if (options.loop)
        return write_loop_wave(source, config, devices, options, buffering, stop, notify, open, gain_db, measure_only);
    const auto& project = whole ? *whole : source;
    const auto assets = asset_bytes(project);
    auto settings = config;
    if (options.tail != WaveTail::automatic) settings.tail = options.tail != WaveTail::cut;
    auto render = prepare_production_render(project, settings, devices, false, stop);
    const auto frames = render.end - render.start;
    TailFollower tail(render, options, settings);
    const unsigned channels = options.mono ? 1u : 2u;
    std::unique_ptr<BoundedTailSink> sink;
    if (!measure_only) {
        auto& output = open(staging_space_bytes(options, config.sample_rate, tail.longest));
        sink = std::make_unique<BoundedTailSink>(
            make_audio_encoder(output, options, config.sample_rate, tail.longest, 0, buffering.wave_buffer_bytes),
            output.staging_directory() / "tail.spill", 512 * 1024, channels);
    }
    notify(ExportStage::rendering, 0, frames);
    WaveExportResult result{config.sample_rate, channels, frames, render.start, render.work, 0, 0,
            render.plan.voices.size() + render.plan.processor_notes, schedule_bytes(render), wave_buffer_bytes,
            sizeof(MixScratch) + playback_block * 2 * (sizeof(float) + sizeof(std::int16_t)),
            assets.decoded, assets.encoded, render.mix.latency, render.plan.effect_tail, false};
    result.options = options;
    std::optional<ListeningStream> listening;
    std::optional<ListeningStream> meter;
    const std::array analyzers{&listening_analyzer("loudness")};
    const bool targeted = has_wave_level_target(options) || options.true_peak_ceiling.has_value();
    if (measure_only || targeted)
        meter.emplace(analyzers, config.sample_rate, channels);
    else if (options.measure)
        listening.emplace(analyzers, config.sample_rate, channels);
    const double gain = gain_db == 0.0 ? 1.0 : std::pow(10.0, gain_db / 20.0);
    const float gain_float = static_cast<float>(gain);
    std::vector<float> mono(playback_block), scaled_left(playback_block), scaled_right(playback_block);
    std::vector<float> meter_frame(playback_block * 2);
    std::uint64_t last_report{};
    std::array<std::int16_t, playback_block> pcm;
    std::array<std::int16_t, playback_block * 2> pcm_stereo;
    process_production_mix(render, buffering.block_frames, stop, [&](std::span<const float> left, std::span<const float> right) {
        const auto count = left.size();
        std::span<const float> out_left = left, out_right = right;
        if (options.mono) {
            for (std::size_t i = 0; i < count; ++i) {
                float value = 0.5f * (left[i] + right[i]);
                if (gain_db != 0.0) value *= gain_float;
                mono[i] = value;
            }
            out_left = std::span(mono).first(count);
            out_right = {};
        } else if (gain_db != 0.0) {
            for (std::size_t i = 0; i < count; ++i) {
                scaled_left[i] = left[i] * gain_float;
                scaled_right[i] = right[i] * gain_float;
            }
            out_left = std::span(scaled_left).first(count);
            out_right = std::span(scaled_right).first(count);
        }
        for (std::size_t i = 0; i < count; ++i) {
            const double l = std::abs(out_left[i]);
            const double r = options.mono ? 0.0 : std::abs(out_right[i]);
            result.left_over_range += l > 1.0;
            result.right_over_range += r > 1.0;
            result.left_peak = std::max(result.left_peak, l);
            result.right_peak = std::max(result.right_peak, r);
            if (std::max(l, r) >= tail.threshold) tail.sounding_end = tail.completed + i + 1;
        }
        if (sink) sink->push(out_left, out_right, tail.guaranteed_end(), stop);
        if (meter) {
            if (options.mono) {
                meter->feed_float(out_left);
            } else {
                for (std::size_t i = 0; i < count; ++i) {
                    meter_frame[2 * i] = out_left[i];
                    meter_frame[2 * i + 1] = out_right[i];
                }
                meter->feed_float(std::span(meter_frame).first(count * 2));
            }
        }
        if (listening) {
            if (options.mono) {
                for (std::size_t i = 0; i < count; ++i) pcm[i] = quantize_pcm16(out_left[i]);
                listening->feed(std::span(pcm).first(count));
            } else {
                for (std::size_t i = 0; i < count; ++i) {
                    pcm_stereo[2 * i] = quantize_pcm16(out_left[i]);
                    pcm_stereo[2 * i + 1] = quantize_pcm16(out_right[i]);
                }
                listening->feed(std::span(pcm_stereo).first(count * 2));
            }
        }
        tail.completed += count;
        if (tail.completed - last_report >= 4096 || tail.completed == frames) {
            notify(ExportStage::rendering, tail.completed, std::max(tail.completed, frames));
            last_report = tail.completed;
        }
    }, {}, [&] { return tail.ringing(); });
    notify(ExportStage::finalizing, tail.completed, tail.completed);
    const auto ending = tail.finish();
    result.effect_tail_frames += ending.rung;
    result.effect_tail_truncated = ending.truncated;
    result.trimmed_frames = ending.trimmed;
    result.frames = ending.frames;
    if (listening) {
        for (const auto& measure : listening->finish({}).whole) {
            if (measure.name == "loudness.integratedLufs") result.loudness_lufs = measure.value;
            // The analyzer hears clamped audio. A float or lossy render can peak above full scale.
            if (measure.name == "loudness.truePeakDbtp" && measure.value)
                result.true_peak_dbtp = std::max(*measure.value, 20 * std::log10(std::max(result.left_peak, result.right_peak)));
        }
    }
    if (meter) {
        const double sample_peak = std::max(result.left_peak, result.right_peak);
        for (const auto& measure : meter->finish({}).whole) {
            if (measure.name == "loudness.integratedLufs") result.loudness_lufs = measure.value;
            if (measure.name == "loudness.truePeakDbtp" && measure.value)
                result.true_peak_dbtp = std::max(*measure.value, sample_peak > 0 ? 20 * std::log10(sample_peak) : *measure.value);
        }
    }
    if (sink) sink->finish(result.frames, stop);
    return result;
}

WaveExportResult export_wave(const Project& source, const RenderConfig& config, const DeviceCatalog& devices,
                             const WaveDestination& target, bool replace, ExportControl& control,
                             const std::function<void(ExportProgress)>& progress, ExportBuffering buffering,
                             const WaveExportOptions& options) {
    WaveExportOptions effective = options;
    if (has_wave_level_target(effective) && !effective.true_peak_ceiling)
        effective.true_peak_ceiling = default_true_peak_ceiling_dbtp;
    validate_wave_options(effective, config.production_stereo, config.sample_rate);
    if (effective.loop && !config.range)
        throw Error(ErrorCode::invalid, "Loop export requires a range or section");
    if (options.solo && !config.tracks.empty())
        throw Error(ErrorCode::invalid, "Choose Solo or chosen tracks, not both");
    std::optional<Project> whole;
    if (!options.solo && any_solo(source)) whole = without_solo(source);
    const auto& project = whole ? *whole : source;
    if (buffering.block_frames == 0 || buffering.block_frames > playback_block ||
        buffering.wave_buffer_bytes < 2 || buffering.wave_buffer_bytes > wave_buffer_bytes ||
        buffering.wave_buffer_bytes % 2 != 0)
        throw Error(ErrorCode::invalid, "Invalid export block or output buffer size");
    const ExportSlot slot;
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
        AtomicFile output(destination, replace, wave_file_bytes(WaveSamples::pcm16, 1, frames));
        WaveWriter writer(output.file(), WaveSamples::pcm16, config.sample_rate, 1, frames, buffering.wave_buffer_bytes);
        writer.append(signal.audio.mono, stop);
        notify(ExportStage::finalizing, frames, frames);
        writer.seal(stop);
        output.publish(publish);
        return {config.sample_rate, 1, frames, signal.start_frame, signal.scheduled_note_frames,
                signal.over_range_samples, 0, 0, 0, wave_buffer_bytes};
    }
    const bool needs_gain = has_wave_level_target(effective) || effective.true_peak_ceiling.has_value();
    double gain_db = 0.0;
    bool capped = false;
    WaveExportResult measured;
    if (needs_gain) {
        measured = write_production_wave(project, config, devices, effective, buffering, stop,
            [](ExportStage, std::uint64_t, std::uint64_t) {}, {}, 0.0, true);
        if (effective.target_lufs) {
            if (!measured.loudness_lufs)
                throw Error(ErrorCode::invalid, "This render is silent or too short to measure integrated loudness");
            gain_db = *effective.target_lufs - *measured.loudness_lufs;
        } else if (effective.target_peak) {
            const double peak = std::max(measured.left_peak, measured.right_peak);
            if (!(peak > 0.0)) throw Error(ErrorCode::invalid, "This render is silent; no peak to target");
            gain_db = *effective.target_peak - 20.0 * std::log10(peak);
        }
        if (const auto ceiling = effective_true_peak_ceiling(effective)) {
            const double peak = std::max(measured.left_peak, measured.right_peak);
            const double source_true_peak = measured.true_peak_dbtp.value_or(peak > 0 ? 20.0 * std::log10(peak)
                                                                                    : -std::numeric_limits<double>::infinity());
            if (std::isfinite(source_true_peak)) {
                const double allowed = *ceiling - source_true_peak;
                if (has_wave_level_target(effective)) {
                    if (gain_db > allowed) {
                        gain_db = allowed;
                        capped = true;
                    }
                } else if (allowed < 0.0) {
                    gain_db = allowed;
                }
            }
        }
    }
    std::optional<AtomicFile> output;
    auto result = write_production_wave(project, config, devices, effective, buffering, stop, notify, [&](std::uint64_t bytes) -> StagedFile& {
        return output.emplace(destination, replace, bytes).file();
    }, gain_db, false);
    if (needs_gain) {
        result.gain_db = gain_db;
        result.target_capped = capped;
    }
    output->publish(publish);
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
    AtomicFile output(destination, true, wave_file_bytes(WaveSamples::pcm16, audio.channels(), audio.frame_count()));
    WaveWriter writer(output.file(), WaveSamples::pcm16, audio.sample_rate, audio.channels(), audio.frame_count());
    writer.append(samples, {});
    writer.seal();
    output.publish();
}

} // namespace kj
