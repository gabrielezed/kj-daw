#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace kj::native::dsp {

inline double decibels(double amplitude) noexcept { return 20 * std::log10(amplitude); }
inline double amplitude(double decibels) noexcept { return std::pow(10., decibels / 20); }
// The share of the old value that a one-pole filter keeps per sample. `time` is one time constant (63 %).
inline double keep(double rate, double seconds) noexcept { return seconds > 0 ? std::exp(-1 / (rate * seconds)) : 0.; }

// Reduction in positive decibels of a downward compressor with a quadratic knee, after Giannoulis, Massberg and Reiss,
// "Digital Dynamic Range Compressor Design", JAES 60 (2012).
inline double compression(double level, double threshold, double ratio, double knee) noexcept {
    const auto over = level - threshold, slope = 1 - 1 / ratio;
    if (2 * over <= -knee) return 0;
    if (2 * over < knee) return slope * (over + knee / 2) * (over + knee / 2) / (2 * knee);
    return slope * over;
}

// The largest of the last values, for a window that can change while it runs. allocate() needs memory, push() does not.
class SlidingMaximum {
public:
    void allocate(std::size_t longest) {
        entries_.assign(longest + 1, {});
        clear();
    }
    void clear() noexcept { first_ = count_ = 0; time_ = 0; }
    // `window` counts the current value and may not exceed the allocated length.
    float push(float value, std::size_t window) noexcept {
        const auto size = entries_.size();
        while (count_ && entries_[(first_ + count_ - 1) % size].value <= value) --count_;
        entries_[(first_ + count_++) % size] = {time_, value};
        while (time_ - entries_[first_].time >= window) {
            first_ = (first_ + 1) % size;
            --count_;
        }
        ++time_;
        return entries_[first_].value;
    }

private:
    struct Entry { std::uint64_t time; float value; };
    std::vector<Entry> entries_;
    std::size_t first_{}, count_{};
    std::uint64_t time_{};
};

// A delay of a fixed number of samples.
class Delay {
public:
    void allocate(std::size_t frames) { line_.assign(frames, 0.f); at_ = 0; }
    void clear(float value = 0) noexcept { std::ranges::fill(line_, value); }
    float push(float value) noexcept {
        if (line_.empty()) return value;
        std::swap(value, line_[at_]);
        at_ = at_ + 1 == line_.size() ? 0 : at_ + 1;
        return value;
    }

private:
    std::vector<float> line_;
    std::size_t at_{};
};

// Second-order low-pass and high-pass with a Butterworth response, as a trapezoidal state variable filter (A. Simper).
class PassFilter {
public:
    void clear() noexcept { a_ = b_ = 0; }
    // Ends a decay before it reaches denormal numbers.
    void rest() noexcept { if (std::abs(a_) + std::abs(b_) < 1e-30) clear(); }
    void tune(double rate, double frequency) noexcept {
        const auto g = std::tan(std::numbers::pi * std::min(.49, frequency / rate));
        g_ = g;
        scale_ = 1 / (1 + g * (g + std::numbers::sqrt2));
    }
    double low(double x) noexcept { return step(x).low; }
    double high(double x) noexcept {
        const auto state = step(x);
        return x - std::numbers::sqrt2 * state.band - state.low;
    }

private:
    struct State { double band, low; };
    State step(double x) noexcept {
        const auto band = (a_ + g_ * (x - b_)) * scale_, low = b_ + g_ * band;
        a_ = 2 * band - a_;
        b_ = 2 * low - b_;
        return {band, low};
    }
    double g_{}, scale_{1}, a_{}, b_{};
};

} // namespace kj::native::dsp
