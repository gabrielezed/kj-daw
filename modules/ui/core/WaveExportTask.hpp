#pragma once

#include <kj/track_export.hpp>
#include <kj/version_export.hpp>
#include <kj/wave_export.hpp>
#include <juce_core/juce_core.h>

#include <filesystem>

namespace kj::ui {

// One background WAV export. The worker writes the atomics and, as its last step, the outcome. The message thread
// publishes that outcome in the fields below it.
struct WaveExportTask {
    enum class State { running, completed, cancelled, failed };

    ExportControl control;
    std::atomic<ExportStage> stage{ExportStage::preparing};
    std::atomic_uint64_t completed{}, total{};
    unsigned sample_rate{48'000};
    juce::String format, estimate;

    struct Outcome {
        State state{State::completed};
        WaveExportResult result{};
        std::optional<TrackExportResult> tracks{};
        std::optional<VersionExportResult> versions{};
        std::string error_code, error;
    } outcome;

    State state{State::running};
    std::filesystem::path path;
    WaveExportResult result{};
    std::optional<TrackExportResult> tracks{}; // In place of `result` when the export wrote separate tracks to a folder.
    std::optional<VersionExportResult> versions{}; // The same for whole mixes of several variants.
    std::string error_code, error;
};

} // namespace kj::ui
