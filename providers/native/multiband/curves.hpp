#pragma once

#include "../dsp/dynamics.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

// The arithmetic of the multiband dynamics at rest, shared by the audio thread, the `band-curve` query and the panel.
namespace kj::native::multiband_detail {

inline constexpr std::size_t bands = 6;
// An edge at either end of its range is open: the band continues to the end of the spectrum.
inline constexpr double lowest_edge = 10, highest_edge = 30'000;
// Range and band output together can ask for more. Beyond this the filters gain nothing that a listener could use.
inline constexpr double largest_change = 60;
// Upward compression must not raise noise: it ends between these levels.
inline constexpr double fade_start = -60, fade_end = -80;

// The gain change of one band in decibels, for a level in dBFS. A positive ratio of 100 means infinite.
struct Curve {
    double above_threshold{}, above_range{}, above_ratio{1}, below_threshold{}, below_range{}, below_ratio{1}, knee{};

    // Above the upper threshold: a negative range compresses, a positive one expands upwards.
    double above(double level) const noexcept {
        return side(level - above_threshold, above_range, above_range < 0 ? 1 - 1 / above_ratio : above_ratio - 1);
    }
    // Below the lower threshold: a positive range compresses upwards, a negative one expands downwards.
    double below(double level) const noexcept {
        return side(std::min(below_threshold, above_threshold) - level, below_range, below_range > 0 ? 1 - 1 / below_ratio : below_ratio - 1);
    }
    // The share of upward compression that remains at a level.
    double fade(double level) const noexcept {
        return below_range > 0 ? std::clamp((level - fade_end) / (fade_start - fade_end), 0., 1.) : 1.;
    }
    double change(double level) const noexcept { return above(level) + below(level) * fade(level); }

private:
    // The distance past a threshold, with a quadratic knee as in dsp::compression.
    double side(double over, double range, double slope) const noexcept {
        double past = 0;
        if (2 * over >= knee) past = over;
        else if (2 * over > -knee) past = (over + knee / 2) * (over + knee / 2) / (2 * knee);
        return std::copysign(std::min(slope * past, std::abs(range)), range);
    }
};

inline double total_change(double dynamic, double output, double mix) noexcept {
    return std::clamp((dynamic + output) * mix, -largest_change, largest_change);
}

// A band is a pair of shelves of `order` 2, 4 or 8: one of gain G at the lower edge and one of 1/G at the upper edge.
// Each shelf has order / 2 sections
//   H(S) = ((S r)^2 + c S r + 1) / ((S / r)^2 + c S / r + 1),   r = G^(1 / (2 order)),   S = s / edge
// so a shelf of G and one of 1/G at the same edge cancel, and a shelf of 0 dB changes neither level nor phase.
inline double damping(std::size_t order, std::size_t section) noexcept {
    return 2 * std::sin(std::numbers::pi * static_cast<double>(2 * section + 1) / static_cast<double>(2 * order));
}
inline double root(std::size_t order, double decibels) noexcept {
    return std::exp(decibels * (std::numbers::ln10 / 20) / static_cast<double>(2 * order));
}
// Decibels of one shelf at a frequency, as an analog filter.
inline double shelf_response(std::size_t order, double edge, double decibels, double frequency) noexcept {
    const auto r = root(order, decibels), s = frequency / edge;
    const auto power = [](double x, double c) { return (1 - x * x) * (1 - x * x) + c * c * x * x; };
    double sum = 0;
    for (std::size_t i = 0; i < order / 2; ++i) sum += std::log10(power(s * r, damping(order, i)) / power(s / r, damping(order, i)));
    return 10 * sum;
}
// Decibels of a band at a frequency.
inline double band_response(std::size_t order, double low, double high, double decibels, double frequency) noexcept {
    return (low > lowest_edge ? shelf_response(order, low, decibels, frequency) : decibels) -
           (high < highest_edge ? shelf_response(order, high, decibels, frequency) : 0.);
}
// Where a band is measured: the middle of its edges on a logarithmic scale.
inline double middle(double low, double high) noexcept { return std::sqrt(low * high); }

} // namespace kj::native::multiband_detail
