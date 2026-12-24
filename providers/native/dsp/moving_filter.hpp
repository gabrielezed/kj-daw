#pragma once

#include "matched.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

// Second-order sections that can move while they sound. A trapezoidal state variable filter keeps its state in a form that
// does not depend on its settings, so it stays stable and free of steps under fast changes (A. Simper, "Linear Trapezoidal
// Integrated SVF"; R. McClellan, DAFx26).
namespace kj::native::dsp {

struct Coefficients {
    double g{}, k{}, high{1}, band{}, low{}; // The gains of the input, the band-pass and the low-pass output.
    static Coefficients from(const Section& section) noexcept {
        const auto& [zeros, poles] = section;
        const auto top = std::max(poles.high, 1e-9), g = std::sqrt(std::max(poles.low / top, 1e-24)), k = 2 * poles.middle / (top * g);
        const auto high = zeros.high / top, middle = 2 * zeros.middle / (top * g), low = zeros.low / std::max(poles.low, 1e-300);
        return {g, k, high, middle - high * k, low - high};
    }
    // The change per frame that reaches `goal` in this many frames, and the place after `count` of them.
    Coefficients towards(const Coefficients& goal, std::size_t frames) const noexcept {
        const auto share = 1 / static_cast<double>(frames);
        return {(goal.g - g) * share, (goal.k - k) * share, (goal.high - high) * share, (goal.band - band) * share, (goal.low - low) * share};
    }
    Coefficients moved(const Coefficients& step, double count) const noexcept {
        return {g + count * step.g, k + count * step.k, high + count * step.high, band + count * step.band, low + count * step.low};
    }
};

// The state of one channel.
struct Memory {
    double a{}, b{};
    // Ends a decay before it reaches denormal numbers.
    void rest() noexcept { if (std::abs(a) + std::abs(b) < 1e-30) a = b = 0; }
};
struct Outputs { double band, low; };
// One frame, with a1 = 1 / (1 + g (g + k)), a2 = g a1 and a3 = g a2. The output of a section is high x + band v1 + low v2.
inline Outputs step(Memory& memory, double x, double a1, double a2, double a3) noexcept {
    const auto rest = x - memory.b, band = a1 * memory.a + a2 * rest, low = memory.b + a2 * memory.a + a3 * rest;
    memory.a = 2 * band - memory.a;
    memory.b = 2 * low - memory.b;
    return {band, low};
}

// Values that a tick computes once and the samples follow in a straight line.
template<std::size_t Frames> struct Smooth {
    double value{}, step{};
    void aim(double goal, bool now) noexcept {
        if (now || std::abs(goal - value) < 1e-9) { value = goal; step = 0; }
        else step = (goal - value) / static_cast<double>(Frames);
    }
    double next() noexcept { return value += step; }
};

} // namespace kj::native::dsp
