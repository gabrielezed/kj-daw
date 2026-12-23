#pragma once

#include <kj/sample_analysis.hpp>

#include <cmath>

namespace kj::sample {

// Every analysis reads the same 10 ms frames of the same reduced signal.
inline constexpr double hop_seconds = 0.010, level_seconds = 0.030;
inline constexpr double silence_floor = -60, silence_below_peak = -50; // dBFS, and dB relative to the loudest frame.

inline double decibels(double power) { return power > 0 ? 10 * std::log10(power) : -200.0; }
inline double semitones(double hz) { return 69 + 12 * std::log2(hz / 440.0); }

struct Signal {
    std::vector<float> samples;
    double rate{};
    std::uint64_t start{}, end{}; // The analyzed range in source frames
    unsigned source_rate{};

    std::ptrdiff_t size() const { return static_cast<std::ptrdiff_t>(samples.size()); }
    float at(std::ptrdiff_t index) const {
        return index < 0 || index >= size() ? 0.0f : samples[static_cast<std::size_t>(index)];
    }
    std::size_t frames() const {
        return std::max<std::size_t>(1, static_cast<std::size_t>(static_cast<double>(size()) / (rate * hop_seconds)));
    }
    std::ptrdiff_t center(std::size_t frame) const {
        return static_cast<std::ptrdiff_t>((static_cast<double>(frame) + 0.5) * rate * hop_seconds);
    }
    // Source frame at a time in seconds from the start of the range.
    std::uint64_t source_frame(double seconds) const {
        return std::min(end, start + static_cast<std::uint64_t>(std::max(0.0, seconds) * source_rate));
    }
    std::uint64_t edge(std::size_t frame) const {
        return frame >= frames() ? end : source_frame(static_cast<double>(frame) * hop_seconds);
    }
};

std::vector<double> hann(std::size_t size);
Signal prepare(const SampleView&, std::stop_token);
std::vector<double> levels(const Signal&, std::stop_token); // dBFS per frame
double silence_level(const std::vector<double>& levels);
SampleNotes notes(const Signal&, const std::vector<double>& levels, std::stop_token);

} // namespace kj::sample
