#pragma once

#include <kj/wave_export.hpp>

#include <string>
#include <vector>

namespace kj {

// Two files per track and a few open handles besides stay within what every supported system allows one process.
inline constexpr std::size_t track_export_max_files = 200;

// Separate files of tracks and groups (ADR-074), all with the same start, length and format.
struct TrackExportOptions {
    WaveExportOptions wave{};              // `measure` does not apply.
    bool before{}, after{true};            // Before the inserts, fader and pan, and after them.
    std::vector<std::uint64_t> channels{}; // Track and group IDs. Empty takes every track and every group that only receives sends.
    bool operator==(const TrackExportOptions&) const = default;
};

struct TrackExportFile {
    std::uint64_t channel;
    bool group, before;
    std::string name, file_name; // Of the channel, and "03 Bass (pre FX).wav".
    double peak{};               // Largest absolute sample before clamping and dither. 1 is full scale.
    std::uint64_t over_range{};  // Samples above full scale. Integer formats clamp them.
};

struct TrackExportSkip {
    std::uint64_t channel;
    bool group;
    std::string name;
    std::string_view reason; // "muted", "empty", or "group" when a group is asked for before its effects only.
};

struct TrackExportPlan {
    std::vector<TrackExportFile> files;
    std::vector<TrackExportSkip> skipped;
    // Added together, the files after effects give the mix without solo: each signal is there once, and nothing that is
    // left out would change it.
    bool adds_up_to_mix{};
};

std::vector<std::uint64_t> default_export_channels(const Project&);
// The tracks and groups without a file of their own, because they are muted or nothing plays on them.
std::vector<TrackExportSkip> external_midi_warnings(const Project&, bool solo = false,
                                                    std::span<const TrackId> only = {},
                                                    std::span<const std::uint64_t> channels = {});
std::vector<TrackExportSkip> silent_channels(const Project&);
// The files an export would write, from the project alone. Throws for unknown or repeated channels, too many files, and
// when nothing is left to write.
TrackExportPlan plan_track_export(const Project&, const TrackExportOptions&);
// "12 files: 6 tracks and groups, before and after effects", for people.
std::string describe_track_export(const TrackExportPlan&, const TrackExportOptions&);

struct TrackExportResult {
    TrackExportPlan plan;
    TrackExportOptions options;
    std::filesystem::path folder;
    unsigned sample_rate{};
    std::uint64_t frames{}, start_frame{}; // Of every file.
    std::uint64_t trimmed_frames{}, effect_tail_frames{};
    bool effect_tail_truncated{};
    std::string_view measurements_stage{"pre-encode"};
    std::uint64_t clipped_samples() const noexcept {
        std::uint64_t total{};
        if (options.wave.format != AudioFileFormat::ogg && options.wave.format != AudioFileFormat::mp3 &&
            options.wave.samples != WaveSamples::float32)
            for (const auto& file : plan.files) total += file.over_range;
        return total;
    }
};

// Renders the project once and writes every file into a new folder, which appears only when all of them are complete.
// Solo is ignored. The caller owns the project and catalog for the call, as for export_wave.
TrackExportResult export_tracks(const Project&, const RenderConfig&, const DeviceCatalog&, const std::filesystem::path& folder,
                                ExportControl&, const TrackExportOptions&,
                                const std::function<void(ExportProgress)>& progress = {});

} // namespace kj
