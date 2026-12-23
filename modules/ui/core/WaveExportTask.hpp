#pragma once

#include <kj/wave_export.hpp>
#include <juce_core/juce_core.h>

#include <filesystem>

namespace kj::ui {

// One background WAV export. The worker writes the atomics. The message thread writes the outcome when it ends.
struct WaveExportTask {
    enum class State { running, completed, cancelled, failed };

    ExportControl control;
    std::atomic<ExportStage> stage{ExportStage::preparing};
    std::atomic_uint64_t completed{}, total{};
    unsigned sample_rate{48'000};
    juce::String format, estimate;

    State state{State::running};
    std::filesystem::path path;
    WaveExportResult result{};
    std::string error_code, error;
};

} // namespace kj::ui
