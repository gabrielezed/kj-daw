#pragma once

#include "../dsp/oversampler.hpp"

#include <cstddef>

// The way to the high rate of kj.distortion and back.
namespace kj::native::distorting {

// Every path of the device passes this many averages of two neighbors: one for each curve of a style, the rest added.
// All styles and the clean signal then stay in time, and one filter at the end restores the treble.
inline constexpr std::size_t averages = 4;

// Raises the rate by two, four or eight. The delays of the filters and the two samples of the averages add up to whole frames.
class Rates {
public:
    static constexpr std::size_t limit = 16;
    static constexpr unsigned latency(unsigned factor) noexcept { return factor == 2 ? 40 : factor == 4 ? 45 : 47; }
    // Frames of the way up, rounded.
    static constexpr std::size_t up_delay(unsigned factor) noexcept { return factor == 2 ? 20 : factor == 4 ? 22 : 23; }
    struct Filters {
        dsp::HalfBand<20> first{};
        dsp::HalfBand<6> second{};
        dsp::HalfBand<5> third{};
    };
    static const Filters& filters() noexcept { static const Filters all; return all; }

    void clear() noexcept { first_.clear(); second_.clear(); third_.clear(); }
    void up(unsigned factor, std::span<const float> input, std::span<float> out) noexcept {
        const auto frames = input.size();
        if (factor == 2) return first_.up(filters().first, input, out);
        first_.up(filters().first, input, std::span(twice_).first(2 * frames));
        const auto twice = std::span<const float>(twice_).first(2 * frames);
        if (factor == 4) return second_.up(filters().second, twice, out);
        second_.up(filters().second, twice, std::span(four_).first(4 * frames));
        third_.up(filters().third, std::span<const float>(four_).first(4 * frames), out);
    }
    void down(unsigned factor, std::span<const float> input, std::span<float> out) noexcept {
        const auto frames = out.size();
        if (factor == 2) return first_.down(filters().first, input, out);
        if (factor == 8) {
            third_.down(filters().third, input, std::span(four_).first(4 * frames));
            input = std::span<const float>(four_).first(4 * frames);
        }
        second_.down(filters().second, input, std::span(twice_).first(2 * frames));
        first_.down(filters().first, std::span<const float>(twice_).first(2 * frames), out);
    }

private:
    dsp::Doubler<20> first_;
    dsp::Doubler<6> second_;
    dsp::Doubler<5> third_;
    std::array<float, 2 * limit> twice_{};
    std::array<float, 4 * limit> four_{};
};

// Restores the treble that the averages take away: the exact inverse of their response up to half the sample rate.
class Treble {
public:
    static constexpr std::size_t delay = 16;
    void design(unsigned factor) {
        constexpr std::size_t steps = 4'096;
        std::array<double, delay + 1> exact{};
        for (std::size_t s = 0; s < steps; ++s) {
            const auto place = std::numbers::pi * (static_cast<double>(s) + .5) / steps;
            const auto wanted = std::pow(std::cos(place / (2. * factor)), -static_cast<double>(averages));
            for (std::size_t n = 0; n <= delay; ++n) exact[n] += wanted * std::cos(place * static_cast<double>(n)) / steps;
        }
        double total = exact[0];
        for (std::size_t n = 1; n <= delay; ++n) total += 2 * (exact[n] *= dsp::kaiser(static_cast<double>(n) / (delay + 1), 4));
        middle_ = static_cast<float>(exact[0] / total);
        for (std::size_t n = 0; n < delay; ++n) taps_[n] = static_cast<float>(exact[n + 1] / total);
    }
    void clear() noexcept { past_ = {}; }
    float push(float value) noexcept {
        const auto* x = past_.push(value);
        return middle_ * x[delay] + dsp::folded(taps_, x + delay - 1, x + delay + 1);
    }

private:
    std::array<float, delay> taps_{};
    float middle_{1};
    dsp::History<2 * delay + 1> past_{};
};

} // namespace kj::native::distorting
