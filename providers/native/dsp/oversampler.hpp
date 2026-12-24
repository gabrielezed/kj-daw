#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <utility>

namespace kj::native::dsp {

// A linear-phase half-band low-pass. Every second tap is zero except the middle one, so only `Side` distinct products remain.
// The filter has 4 * Side - 1 taps and delays by 2 * Side - 1 samples at the high rate.
template<std::size_t Side> struct HalfBand {
    std::array<float, Side> taps{}; // From the middle outwards: offsets 1, 3, 5 and so on.

    // A Kaiser window of about 100 dB.
    HalfBand() {
        constexpr double beta = 10.06;
        const auto bessel = [](double x) {
            double sum = 1, term = 1;
            for (int i = 1; i < 60; ++i) sum += term *= (x / (2 * i)) * (x / (2 * i));
            return sum;
        };
        double total = 0;
        std::array<double, Side> exact{};
        for (std::size_t i = 0; i < Side; ++i) {
            const auto offset = static_cast<double>(2 * i + 1), edge = offset / static_cast<double>(2 * Side);
            exact[i] = (i % 2 ? -1.0 : 1.0) / (std::numbers::pi * offset) * bessel(beta * std::sqrt(1 - edge * edge)) / bessel(beta);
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
            float sum = 0;
            for (std::size_t i = 0; i < Side; ++i) sum += filter.taps[i] * (x[Side - 1 - i] + x[Side + i]);
            output[2 * n] = 2 * sum;
            output[2 * n + 1] = x[Side];
        }
    }
    // `input` holds twice as many samples as `output`.
    void down(const HalfBand<Side>& filter, std::span<const float> input, std::span<float> output) noexcept {
        for (std::size_t n = 0; n < output.size(); ++n) {
            const auto* x = even_.push(input[2 * n]);
            const auto* middle = odd_.push(input[2 * n + 1]);
            float sum = 0;
            for (std::size_t i = 0; i < Side; ++i) sum += filter.taps[i] * (x[Side - 1 - i] + x[Side + i]);
            output[n] = .5f * middle[Side - 1] + sum;
        }
    }

private:
    // The last 2 * Side samples, oldest first, without moving them on every push.
    struct History {
        static constexpr std::size_t length = 2 * Side;
        std::array<float, 2 * length> values{};
        std::size_t at{};
        const float* push(float value) noexcept {
            values[at] = values[at + length] = value;
            at = at + 1 == length ? 0 : at + 1;
            return values.data() + at;
        }
    };
    History up_{}, even_{}, odd_{};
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
