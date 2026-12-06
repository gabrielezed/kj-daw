#pragma once

#include <kj/render.hpp>

namespace kj {

struct FrameRange {
    std::uint64_t start, end;
};

inline constexpr unsigned max_waveform_bins = 256;

struct AnalysisConfig {
    std::optional<FrameRange> range;
    unsigned bins{};
};

struct WaveformBin {
    FrameRange frames;
    double minimum, maximum;
};

struct SignalAnalysis {
    FrameRange frames;
    double peak{}, rms{};
    std::optional<double> peak_dbfs, rms_dbfs;
    std::uint64_t peak_frame{}, saturation_samples{};
    std::vector<WaveformBin> waveform;
};

FrameRange analysis_range(std::uint64_t frames, const AnalysisConfig& config);
// Both signed PCM16 endpoints map to unit magnitude.
SignalAnalysis analyze_signal(const OfflineAudio& audio, const AnalysisConfig& config = {},
                              std::stop_token stop = {}, unsigned channel = 0);

} // namespace kj
