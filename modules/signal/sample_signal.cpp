#include "sample_signal.hpp"

#include <algorithm>
#include <numbers>

namespace kj {

using namespace sample;

void check_sample_range(FrameRange range, std::uint64_t frames, unsigned rate) {
    if (range.start >= range.end || range.end > frames)
        throw Error(ErrorCode::invalid, "Choose a non-empty frame range inside the sample's " + std::to_string(frames) + " frames");
    if (range.end - range.start > std::uint64_t{rate} * sample_analysis_max_seconds)
        throw Error(ErrorCode::limit, "Select at most " + std::to_string(sample_analysis_max_seconds) + " seconds of the sample");
}

void signal_fft(std::vector<std::complex<double>>& values) {
    const auto n = values.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        auto bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(values[i], values[j]);
    }
    for (std::size_t length = 2; length <= n; length <<= 1) {
        const auto angle = -2 * std::numbers::pi / static_cast<double>(length);
        const std::complex<double> step(std::cos(angle), std::sin(angle));
        for (std::size_t i = 0; i < n; i += length) {
            std::complex<double> w(1);
            for (std::size_t k = 0; k < length / 2; ++k, w *= step) {
                const auto u = values[i + k], v = values[i + k + length / 2] * w;
                values[i + k] = u + v;
                values[i + k + length / 2] = u - v;
            }
        }
    }
}

// Sums to mono, removes the mean and divides rates of 40 kHz and more by a whole factor, to at least 20 kHz.
std::vector<double> sample::hann(std::size_t size) {
    std::vector<double> window(size);
    for (std::size_t i = 0; i < size; ++i)
        window[i] = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(size));
    return window;
}

Signal sample::prepare(const SampleView& view, std::stop_token stop) {
    const auto& [input, rate, channels, range] = view;
    if (rate == 0 || channels == 0 || input.size() % channels != 0) throw Error(ErrorCode::invalid, "Invalid sample layout");
    check_sample_range(range, input.size() / channels, rate);
    const auto frames = static_cast<std::ptrdiff_t>(range.end - range.start);
    std::vector<float> mono(static_cast<std::size_t>(frames));
    double mean = 0;
    for (std::size_t i = 0; i < mono.size(); ++i) {
        if (i % 65536 == 0) check_audio_stop(stop);
        float sum = 0;
        for (unsigned c = 0; c < channels; ++c) sum += input[(static_cast<std::size_t>(range.start) + i) * channels + c];
        mono[i] = sum / static_cast<float>(channels);
        mean += mono[i];
    }
    mean /= static_cast<double>(frames);
    for (auto& sample : mono) sample -= static_cast<float>(mean);
    const auto factor = static_cast<std::ptrdiff_t>(std::max(1u, rate / 20'000));
    if (factor == 1) return {std::move(mono), static_cast<double>(rate), range.start, range.end, rate};
    const auto half = 8 * factor;
    std::vector<float> taps(static_cast<std::size_t>(2 * half + 1));
    double gain = 0;
    for (std::ptrdiff_t i = -half; i <= half; ++i) {
        const auto x = std::numbers::pi * 0.9 * static_cast<double>(i) / static_cast<double>(factor);
        const auto tap = (i == 0 ? 1 : std::sin(x) / x) *
                         (0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1)));
        taps[static_cast<std::size_t>(i + half)] = static_cast<float>(tap);
        gain += tap;
    }
    Signal result{std::vector<float>(static_cast<std::size_t>((frames + factor - 1) / factor)),
                  static_cast<double>(rate) / static_cast<double>(factor), range.start, range.end, rate};
    for (std::ptrdiff_t out = 0; out < result.size(); ++out) {
        if (out % 16384 == 0) check_audio_stop(stop);
        const auto center = out * factor;
        float sum = 0;
        for (auto i = std::max(-half, -center); i <= std::min(half, frames - 1 - center); ++i)
            sum += taps[static_cast<std::size_t>(i + half)] * mono[static_cast<std::size_t>(center + i)];
        result.samples[static_cast<std::size_t>(out)] = sum / static_cast<float>(gain);
    }
    return result;
}

std::vector<double> sample::levels(const Signal& signal, std::stop_token stop) {
    const auto half = static_cast<std::ptrdiff_t>(signal.rate * level_seconds / 2);
    std::vector<double> window(static_cast<std::size_t>(2 * half + 1));
    double weight = 0;
    for (auto i = -half; i <= half; ++i) {
        const auto w = 0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1));
        window[static_cast<std::size_t>(i + half)] = w;
        weight += w;
    }
    std::vector<double> result(signal.frames());
    for (std::size_t f = 0; f < result.size(); ++f) {
        if (f % 256 == 0) check_audio_stop(stop);
        double sum = 0;
        for (auto i = -half; i <= half; ++i) {
            const double x = signal.at(signal.center(f) + i);
            sum += window[static_cast<std::size_t>(i + half)] * x * x;
        }
        result[f] = decibels(sum / weight);
    }
    return result;
}

double sample::silence_level(const std::vector<double>& levels) {
    return std::max(silence_floor, *std::ranges::max_element(levels) + silence_below_peak);
}

} // namespace kj
