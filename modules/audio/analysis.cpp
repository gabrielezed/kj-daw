#include <kj/analysis.hpp>

#include <algorithm>
#include <cmath>

namespace kj {
namespace {

double linear(std::int16_t sample) {
    return static_cast<double>(sample) / (sample < 0 ? 32768.0 : 32767.0);
}

} // namespace

FrameRange analysis_range(std::uint64_t frames, const AnalysisConfig& config) {
    if (config.bins > max_waveform_bins) throw Error(ErrorCode::limit, "Too many waveform bins");
    const auto range = config.range.value_or(FrameRange{0, frames});
    if (range.start >= range.end || range.end > frames)
        throw Error(ErrorCode::invalid, "Analysis requires a non-empty interval inside the render");
    return range;
}

SignalAnalysis analyze_signal(const OfflineAudio& audio, const AnalysisConfig& config, std::stop_token stop, unsigned channel) {
    const auto channels = audio.channels();
    const auto& samples = audio.is_stereo ? audio.stereo : audio.mono;
    if (channel >= channels || samples.size() % channels != 0)
        throw Error(ErrorCode::invalid, "Invalid analysis channel or PCM layout");
    const auto frames = analysis_range(audio.frame_count(), config);
    const auto length = frames.end - frames.start;
    const auto bins = std::min<std::uint64_t>(config.bins, length);
    const auto groups = std::max<std::uint64_t>(1, bins);
    SignalAnalysis result{};
    result.frames = frames;
    result.peak_frame = frames.start;
    result.waveform.reserve(static_cast<std::size_t>(bins));
    double squares = 0;
    for (std::uint64_t group = 0; group < groups; ++group) {
        const auto boundary = [&](std::uint64_t index) {
            return frames.start + (length / groups) * index + (length % groups) * index / groups;
        };
        const auto begin = boundary(group), end = boundary(group + 1);
        WaveformBin bin{{begin, end}, 1, -1};
        for (auto frame = begin; frame < end; ++frame) {
            if ((frame - begin) % 4096 == 0) check_audio_stop(stop);
            const auto sample = samples[static_cast<std::size_t>(frame * channels + channel)];
            const auto value = linear(sample);
            const auto magnitude = std::abs(value);
            if (magnitude > result.peak) {
                result.peak = magnitude;
                result.peak_frame = frame;
            }
            squares += value * value;
            result.saturation_samples += sample <= -32767 || sample == 32767;
            bin.minimum = std::min(bin.minimum, value);
            bin.maximum = std::max(bin.maximum, value);
        }
        if (bins) result.waveform.push_back(bin);
    }
    result.rms = std::sqrt(squares / static_cast<double>(length));
    if (result.peak > 0) {
        result.peak_dbfs = 20 * std::log10(result.peak);
        result.rms_dbfs = 20 * std::log10(result.rms);
    }
    return result;
}

} // namespace kj
