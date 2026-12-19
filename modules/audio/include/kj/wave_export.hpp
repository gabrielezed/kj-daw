#pragma once

#include <kj/render.hpp>

#include <atomic>
#include <functional>

namespace kj {

class ExportControl;
class OutputDestination;

inline constexpr unsigned wave_export_max_seconds = 7200;
inline constexpr std::uint64_t wave_export_max_note_frames = 4'000'000'000ULL;

enum class ExportStage { preparing, rendering, finalizing };

struct ExportProgress {
    ExportStage stage;
    std::uint64_t completed_frames{}, total_frames{};
};

struct WaveExportResult {
    unsigned sample_rate, channels;
    std::uint64_t frames, start_frame, occurrence_frames;
    std::uint64_t left_over_range, right_over_range;
    std::size_t sounding_occurrences{}, schedule_bytes{}, output_buffer_bytes{}, processing_scratch_bytes{};
    std::uint64_t decoded_asset_bytes{}, encoded_asset_bytes{};
    std::uint64_t compensation_frames{};
    std::uint64_t effect_tail_frames{};
    bool effect_tail_truncated{};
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
                                       const std::function<void(ExportProgress)>&, ExportBuffering);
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
                                       const std::function<void(ExportProgress)>&, ExportBuffering);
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
                             ExportBuffering buffering = {});

} // namespace kj
