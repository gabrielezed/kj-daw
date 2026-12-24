#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <utility>

namespace kj::native::dsp {

// The shape of a Kaiser window with about 100 and 113 dB of rejection.
inline constexpr double kaiser_100 = 10.06, kaiser_113 = 11.49;
// `edge` is the distance from the middle, 1 at the end of the window.
inline double kaiser(double edge, double beta) {
    const auto bessel = [](double x) {
        double sum = 1, term = 1;
        for (int i = 1; i < 60; ++i) sum += term *= (x / (2 * i)) * (x / (2 * i));
        return sum;
    };
    return bessel(beta * std::sqrt(1 - edge * edge)) / bessel(beta);
}

// The sum of taps[i] * (before[-i] + after[i]). Four independent sums let compilers use vector instructions.
template<std::size_t Count> float folded(const std::array<float, Count>& taps, const float* before, const float* after) noexcept {
    std::array<float, 4> sums{};
    constexpr auto whole = Count / 4 * 4;
    for (std::size_t i = 0; i < whole; i += 4)
        for (std::size_t lane = 0; lane < 4; ++lane) sums[lane] += taps[i + lane] * (*(before - i - lane) + after[i + lane]);
    for (auto i = whole; i < Count; ++i) sums[i % 4] += taps[i] * (*(before - i) + after[i]);
    return (sums[0] + sums[2]) + (sums[1] + sums[3]);
}

// The last `Length` samples, oldest first, without moving them on every push.
template<std::size_t Length> struct History {
    std::array<float, 2 * Length> values{};
    std::size_t at{};
    const float* push(float value) noexcept {
        values[at] = values[at + Length] = value;
        at = at + 1 == Length ? 0 : at + 1;
        return values.data() + at;
    }
};

// A linear-phase low-pass with 2 * Side + 1 taps, which delays by `Side` samples. `cutoff` is the middle of the transition
// as a share of the sample rate.
template<std::size_t Side> class LowPass {
public:
    static constexpr std::size_t delay = Side;
    LowPass(double cutoff, double beta) {
        std::array<double, Side> exact{};
        double total = 2 * cutoff;
        for (std::size_t i = 0; i < Side; ++i) {
            const auto offset = static_cast<double>(i + 1);
            exact[i] = std::sin(2 * std::numbers::pi * cutoff * offset) / (std::numbers::pi * offset) * kaiser(offset / static_cast<double>(Side + 1), beta);
            total += 2 * exact[i];
        }
        middle_ = static_cast<float>(2 * cutoff / total);
        for (std::size_t i = 0; i < Side; ++i) taps_[i] = static_cast<float>(exact[i] / total);
    }
    void clear() noexcept { past_ = {}; }
    float push(float value) noexcept {
        const auto* x = past_.push(value);
        return middle_ * x[Side] + folded(taps_, x + Side - 1, x + Side + 1);
    }

private:
    std::array<float, Side> taps_{};
    float middle_{};
    History<2 * Side + 1> past_{};
};

// A linear-phase half-band low-pass. Every second tap is zero except the middle one, so only `Side` distinct products remain.
// The filter has 4 * Side - 1 taps and delays by 2 * Side - 1 samples at the high rate.
template<std::size_t Side> struct HalfBand {
    std::array<float, Side> taps{}; // From the middle outwards: offsets 1, 3, 5 and so on.

    explicit HalfBand(double beta = kaiser_100) {
        double total = 0;
        std::array<double, Side> exact{};
        for (std::size_t i = 0; i < Side; ++i) {
            const auto offset = static_cast<double>(2 * i + 1);
            exact[i] = (i % 2 ? -1.0 : 1.0) / (std::numbers::pi * offset) * kaiser(offset / static_cast<double>(2 * Side), beta);
            total += 2 * exact[i];
        }
        // The odd taps sum to one half, so a constant passes unchanged on both phases.
        for (std::size_t i = 0; i < Side; ++i) taps[i] = static_cast<float>(exact[i] * .5 / total);
    }
};

// One doubling of the sample rate for one channel, and the way back.
template<std::size_t Side> class Doubler {
public:
    static constexpr std::size_t delay = 2 * Side - 1; // Of one direction, at the high rate.

    void clear() noexcept { up_ = {}; even_ = {}; odd_ = {}; }

    // `output` holds twice as many samples as `input`.
    void up(const HalfBand<Side>& filter, std::span<const float> input, std::span<float> output) noexcept {
        for (std::size_t n = 0; n < input.size(); ++n) {
            const auto* x = up_.push(input[n]);
            // The newest sample is x[2 * Side - 1]. The even phase interpolates, the odd phase is the delayed input.
            output[2 * n] = 2 * folded(filter.taps, x + Side - 1, x + Side);
            output[2 * n + 1] = x[Side];
        }
    }
    // `input` holds twice as many samples as `output`.
    void down(const HalfBand<Side>& filter, std::span<const float> input, std::span<float> output) noexcept {
        for (std::size_t n = 0; n < output.size(); ++n) {
            const auto* x = even_.push(input[2 * n]);
            const auto* middle = odd_.push(input[2 * n + 1]);
            output[n] = .5f * middle[Side - 1] + folded(filter.taps, x + Side - 1, x + Side);
        }
    }

private:
    History<2 * Side> up_{}, even_{}, odd_{};
};

// Raises the rate of one channel by one, two or four with a whole number of frames of delay for the way up and down.
class Oversampler {
public:
    Oversampler() { (void)wide(); (void)narrow(); } // Computes the shared filters before the audio thread needs them.
    static constexpr unsigned latency(unsigned factor) noexcept {
        return factor == 1 ? 0 : factor == 2 ? first_delay : first_delay + second_delay;
    }
    void clear() noexcept { first_.clear(); second_.clear(); late_ = 0; }

    // At most `limit` input frames in one call.
    static constexpr std::size_t limit = 256;
    void up(unsigned factor, std::span<const float> input, std::span<float> output) noexcept {
        if (factor == 1) { std::copy(input.begin(), input.end(), output.begin()); return; }
        if (factor == 2) { first_.up(wide(), input, output); return; }
        const auto middle = std::span(scratch_).first(2 * input.size());
        first_.up(wide(), input, middle);
        second_.up(narrow(), middle, output);
    }
    void down(unsigned factor, std::span<const float> input, std::span<float> output) noexcept {
        if (factor == 1) { std::copy(input.begin(), input.end(), output.begin()); return; }
        if (factor == 2) { first_.down(wide(), input, output); return; }
        const auto middle = std::span(scratch_).first(2 * output.size());
        second_.down(narrow(), input, middle);
        // The second stage delays by half a frame too little. One sample at the double rate completes it.
        for (auto& sample : middle) std::swap(sample, late_);
        first_.down(wide(), middle, output);
    }

private:
    static constexpr std::size_t wide_side = 20, narrow_side = 6;
    static constexpr unsigned first_delay = 2 * wide_side - 1, second_delay = narrow_side;
    static const HalfBand<wide_side>& wide() noexcept { static const HalfBand<wide_side> filter; return filter; }
    static const HalfBand<narrow_side>& narrow() noexcept { static const HalfBand<narrow_side> filter; return filter; }
    Doubler<wide_side> first_{};
    Doubler<narrow_side> second_{};
    std::array<float, 2 * limit> scratch_{};
    float late_{};
};

} // namespace kj::native::dsp
