#pragma once

#include <kj/render.hpp>

#include <array>
#include <atomic>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kj {

class ExportControl;
class OutputDestination;
struct TrackExportOptions;
struct TrackExportResult;
struct ExportVersion;
struct VersionExportResult;

inline constexpr unsigned wave_export_max_seconds = 7200;
inline constexpr std::uint64_t wave_export_max_note_frames = 4'000'000'000ULL;

enum class ExportStage { preparing, rendering, finalizing };

struct ExportProgress {
    ExportStage stage;
    std::uint64_t completed_frames{}, total_frames{};
};

enum class AudioFileFormat { wav, flac, ogg, mp3 };
enum class WaveSamples { pcm16, pcm24, float32 };
// automatic keeps the tail of a whole arrangement and cuts a range at its end. trim ends the file shortly after
// the last sample above a threshold, also when the sound stops before the arrangement or range does.
enum class WaveTail { automatic, full, trim, cut };

inline constexpr int wave_silence_min_db = -96, wave_silence_max_db = -48, wave_silence_default_db = -80;
inline constexpr int vorbis_quality_min = 0, vorbis_quality_max = 10, vorbis_quality_default = 6;
inline constexpr std::array<unsigned, 4> mp3_bitrates_kbps{128, 192, 256, 320};
inline constexpr unsigned mp3_bitrate_default_kbps = 192;
inline constexpr std::array<unsigned, 2> mp3_sample_rates{44'100, 48'000};
inline constexpr unsigned wave_trim_hold_ms = 250; // Kept after the last sample above the threshold.
// ADR-070: where effects may ring for longer than playback_effect_tail_seconds, the file follows the sound itself until it
// stays silent for wave_ring_silence_seconds, which spans the gap between slow echoes.
inline constexpr unsigned wave_tail_max_seconds = 60, wave_ring_silence_seconds = 5;
inline constexpr double default_true_peak_ceiling_dbtp = -1.0;
inline constexpr double wave_target_min_lufs = -70.0, wave_target_max_lufs = 0.0;
inline constexpr double wave_target_min_db = -96.0, wave_target_max_db = 0.0;

// Everything but the default sample format and tail requires the production profile.
struct WaveExportOptions {
    WaveSamples samples{WaveSamples::pcm16};
    bool dither{};                            // Triangular, one step wide each way. Integer WAV and FLAC only.
    WaveTail tail{WaveTail::automatic};
    int silence_db{wave_silence_default_db};  // Trim threshold in dBFS.
    bool measure{};                           // Adds loudness and true peak to the result.
    bool solo{};                              // Exports only what Solo leaves audible. Off, Solo is ignored (ADR-073).
    AudioFileFormat format{AudioFileFormat::wav};
    std::optional<int> quality{};             // OGG Vorbis quality (0..10; unset uses vorbis_quality_default).
    std::optional<unsigned> bitrate_kbps{};   // MP3 constant bitrate (128, 192, 256 or 320; unset uses mp3_bitrate_default_kbps).
    bool mono{};                              // Fold the production mix to (left + right) / 2 on one channel.
    std::optional<double> target_lufs{};      // Integrated BS.1770 loudness target in LUFS.
    std::optional<double> target_peak{};      // Sample-peak target in dBFS.
    std::optional<double> true_peak_ceiling{}; // True-peak ceiling in dBTP; defaults to -1 with a target.
    bool loop{};                              // Render the chosen range as a seamless periodic loop in a WAV file.
    bool operator==(const WaveExportOptions&) const = default;
};
// The ceiling a request applies with a target; null when no target or ceiling was asked for.
inline std::optional<double> effective_true_peak_ceiling(const WaveExportOptions& options) noexcept {
    if (options.true_peak_ceiling) return options.true_peak_ceiling;
    if (options.target_lufs || options.target_peak) return default_true_peak_ceiling_dbtp;
    return std::nullopt;
}
inline bool has_wave_level_target(const WaveExportOptions& options) noexcept {
    return options.target_lufs.has_value() || options.target_peak.has_value();
}

std::string_view audio_file_format_name(AudioFileFormat) noexcept; // "wav", "flac", "ogg" or "mp3".
std::string_view audio_file_extension(AudioFileFormat) noexcept;   // ".wav", ".flac", ".ogg" or ".mp3".
AudioFileFormat parse_audio_file_format(std::string_view);
unsigned vorbis_approx_kbps(int quality) noexcept;                 // Nominal stereo kbps for OGG Vorbis quality 0..10.
std::string_view wave_samples_name(WaveSamples) noexcept; // "pcm16", "pcm24" or "float32".
std::string_view wave_tail_name(WaveTail) noexcept;       // "auto", "full", "trim" or "cut".
WaveSamples parse_wave_samples(std::string_view);
WaveTail parse_wave_tail(std::string_view);
// Throws invalid for an unusable combination (including unsupported sample rate for MP3 when rate is supplied).
// `production_stereo` selects the production profile; options.mono folds it to one channel.
void validate_wave_options(const WaveExportOptions&, bool production_stereo,
                           std::optional<unsigned> sample_rate = std::nullopt);
// The options in words, for people: "24-bit PCM, dithered, stops when silent (-80 dBFS)".
std::string describe_wave_options(const WaveExportOptions&);

// What a production export will hold before its tail, from the tempo map alone.
struct WaveEstimate {
    std::uint64_t frames, bytes; // Without the tail. Trimming can end the file earlier.
    bool may_have_tail;
    bool size_estimated{};       // True for compressed formats whose exact size depends on audio content.
};
WaveEstimate estimate_wave(const Project&, const RenderConfig&, const WaveExportOptions&);

struct WaveExportResult {
    unsigned sample_rate, channels;
    std::uint64_t frames, start_frame, occurrence_frames;
    std::uint64_t left_over_range, right_over_range;
    std::size_t sounding_occurrences{}, schedule_bytes{}, output_buffer_bytes{}, processing_scratch_bytes{};
    std::uint64_t decoded_asset_bytes{}, encoded_asset_bytes{};
    std::uint64_t compensation_frames{};
    std::uint64_t effect_tail_frames{};
    bool effect_tail_truncated{}; // The effects were still audible where the longest tail ends.
    WaveExportOptions options{};
    std::uint64_t trimmed_frames{};             // Silence removed from the end by WaveTail::trim.
    double left_peak{}, right_peak{};           // Largest absolute sample before clamping and dither. 1 is full scale.
    std::optional<double> loudness_lufs{}, true_peak_dbtp{}; // Null for silence, and unless measured.
    std::string_view measurements_stage{"pre-encode"}; // Peak, loudness and over-range are measured before encoding.
    double gain_db{};             // Static gain applied to meet a target or ceiling; 0 for plain exports.
    bool target_capped{};         // True when the true-peak ceiling limited a requested level target.
    std::uint64_t loop_frames{};  // Frames in the written loop pass; zero for a non-loop export.
    double loop_boundary_step{};  // Largest sample step across the wrap from the pass end to the next pass start.
    double loop_pass_difference{};// Largest sample difference between the written pass and the following pass.
    std::vector<std::string> loop_warnings{}; // Free-running modulation or passes that did not match.
    // Samples that an integer format clamped. Float and lossy files do not integer-clamp.
    std::uint64_t clipped_samples() const noexcept {
        if (options.format == AudioFileFormat::ogg || options.format == AudioFileFormat::mp3) return 0;
        return options.samples == WaveSamples::float32 ? 0 : left_over_range + right_over_range;
    }
};

struct ExportBuffering {
    std::size_t block_frames{256};
    std::size_t wave_buffer_bytes{64 * 1024};
};

class WaveDestination {
public:
    const std::filesystem::path& path() const noexcept;
    bool exists() const noexcept;

private:
    friend WaveDestination select_wave_destination(const std::filesystem::path&, const std::filesystem::path&);
    friend WaveExportResult export_wave(const Project&, const RenderConfig&, const DeviceCatalog&,
                                       const WaveDestination&, bool, ExportControl&,
                                       const std::function<void(ExportProgress)>&, ExportBuffering, const WaveExportOptions&);
    explicit WaveDestination(std::shared_ptr<const OutputDestination> output) : output_(std::move(output)) {}
    std::shared_ptr<const OutputDestination> output_;
};

class ExportControl {
public:
    // A successful request wins against the final native publication boundary.
    bool cancel() noexcept;

private:
    friend WaveExportResult export_wave(const Project&, const RenderConfig&, const DeviceCatalog&,
                                       const WaveDestination&, bool, ExportControl&,
                                       const std::function<void(ExportProgress)>&, ExportBuffering, const WaveExportOptions&);
    friend TrackExportResult export_tracks(const Project&, const RenderConfig&, const DeviceCatalog&, const std::filesystem::path&,
                                           ExportControl&, const TrackExportOptions&, const std::function<void(ExportProgress)>&);
    friend VersionExportResult export_versions(std::span<const ExportVersion>, const RenderConfig&, const DeviceCatalog&,
                                               const std::filesystem::path&, const std::string&, ExportControl&, const WaveExportOptions&,
                                               const std::function<void(ExportProgress)>&);
    enum class State { active, cancelled, publishing };
    std::atomic<State> state_{State::active};
    std::stop_source stop_;
    void begin_publication();
};

// Inspect the exact target before requesting overwrite confirmation.
WaveDestination select_wave_destination(const std::filesystem::path&,
                                         const std::filesystem::path& source_project = {});

// The caller owns an immutable snapshot, its resources and catalog for the call.
// One control per export. Progress runs on the calling thread.
WaveExportResult export_wave(const Project&, const RenderConfig&, const DeviceCatalog&,
                             const WaveDestination&, bool replace, ExportControl&,
                             const std::function<void(ExportProgress)>& progress = {},
                             ExportBuffering buffering = {}, const WaveExportOptions& options = {});

} // namespace kj
