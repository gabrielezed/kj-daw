#pragma once

#include "../dsp/matched.hpp"

#include <span>

// MIX-006 (#174). What one band of the equalizer is: its settings, its analog prototype and the digital sections that follow it.
// The engine, the linear-phase kernels, the `response` query and the panel all read the curve from here.
namespace kj::native::eq {

inline constexpr std::size_t band_count = 16, most_sections = 8;

enum class Shape { bell, low_shelf, high_shelf, low_cut, high_cut, notch, tilt };
enum class Placement { stereo, left, right, mid, side };

struct Band {
    Shape shape{};
    double frequency{1000}, gain{}, q{1};
    int order{2}; // Of cuts and shelves: 6 dB per octave each.
    bool operator==(const Band&) const = default;
};

constexpr bool has_gain(Shape shape) noexcept {
    return shape == Shape::bell || shape == Shape::low_shelf || shape == Shape::high_shelf || shape == Shape::tilt;
}
constexpr bool has_range(Shape shape) noexcept { return has_gain(shape) && shape != Shape::tilt; }

struct Sections {
    std::array<dsp::Section, most_sections> list{};
    std::size_t count{};
    void add(const dsp::Section& section) noexcept { list[count++] = section; }
    std::span<const dsp::Section> view() const noexcept { return {list.data(), count}; }
    std::complex<double> response(double t) const noexcept {
        std::complex<double> product = 1;
        for (const auto& section : view()) product *= section.response(t);
        return product;
    }
    double magnitude(double t) const noexcept {
        double product = 1;
        for (const auto& section : view()) product *= section.power(t);
        return std::sqrt(product);
    }
};

// The variable t of a section at a frequency.
inline double place(double frequency, double rate) noexcept { return std::tan(std::numbers::pi * std::min(frequency / rate, .499999)); }

namespace detail {
// Middle coefficient of each pair of poles of a Butterworth filter. The pair next to the frequency axis takes `q`, so 1 is the
// flattest curve and more adds a resonance.
template<class Use> void butterworth(int order, double q, Use use) noexcept {
    for (int i = 0; i < order / 2; ++i) {
        const auto middle = 2 * std::sin(std::numbers::pi * (2 * i + 1) / (2 * order));
        use(i == 0 ? middle / q : middle);
    }
}

// A tilt is a chain of poles and zeros on the real axis, evenly spaced over the octaves (J. O. Smith, "Spectral Tilt Filters").
// The poles stay in place and the distance to the zeros sets the slope.
inline constexpr int tilt_poles = 2 * static_cast<int>(most_sections);
inline constexpr double tilt_first = 1.5, tilt_ratio = 2.05;
} // namespace detail

// `gain` of a tilt is reached five octaves above the frequency, and its opposite five octaves below.
inline constexpr double tilt_octaves = 5;

// The analog curve that the digital one follows, as a gain at a frequency. For the tests and the documentation.
inline double analog_magnitude(const Band& band, double frequency) noexcept {
    using namespace detail;
    const auto w = frequency / band.frequency, square = w * w;
    const auto quadratic = [&](double low, double middle, double high) { return std::norm(std::complex(low - high * square, middle * w)); };
    double power = 1;
    switch (band.shape) {
    case Shape::bell: {
        const auto a = std::pow(10., band.gain / 40);
        power = quadratic(1, a / band.q, 1) / quadratic(1, 1 / (a * band.q), 1);
        break;
    }
    case Shape::notch: power = quadratic(1, 0, 1) / quadratic(1, 1 / band.q, 1); break;
    case Shape::tilt: return std::pow(10., band.gain / 20 * std::log2(w) / tilt_octaves);
    case Shape::low_cut:
    case Shape::high_cut:
        if (band.order == 1) power = (band.shape == Shape::low_cut ? square : 1.) / quadratic(1, 1, 0);
        butterworth(band.order, band.q, [&](double middle) {
            power *= (band.shape == Shape::low_cut ? square * square : 1.) / quadratic(1, middle, 1);
        });
        break;
    case Shape::low_shelf:
    case Shape::high_shelf: {
        const auto a = std::pow(10., band.gain / (40. * band.order)), a2 = a * a;
        const bool low = band.shape == Shape::low_shelf;
        if (band.order == 1) power = low ? quadratic(a, 1, 0) / quadratic(1 / a, 1, 0) : quadratic(1, a, 0) / quadratic(1, 1 / a, 0);
        butterworth(band.order, band.q, [&](double middle) {
            power *= low ? quadratic(a2, middle * a, 1) / quadratic(1 / a2, middle / a, 1) : quadratic(1, middle * a, a2) / quadratic(1, middle / a, 1 / a2);
        });
        break;
    }
    }
    return std::sqrt(power);
}

// The digital sections of a band. A cut is the exact inverse of the same boost.
inline Sections design(const Band& band, double rate) noexcept {
    using namespace detail;
    using dsp::Analog;
    using dsp::Matched;
    Sections out;
    const auto x = 2 * band.frequency / rate;
    switch (band.shape) {
    case Shape::bell: {
        const auto a = std::pow(10., std::abs(band.gain) / 40);
        const auto boost = Matched::zeros_fitted({{1, a / band.q, 1}, {1, 1 / (a * band.q), 1}}, x);
        out.add(band.gain < 0 ? boost.inverse() : boost);
        break;
    }
    case Shape::low_shelf:
    case Shape::high_shelf: {
        // A high shelf is a gain and the inverse low shelf, which is easier to match.
        const auto a = std::pow(10., std::abs(band.gain) / (40. * band.order)), a2 = a * a;
        const bool low = band.shape == Shape::low_shelf, inverse = low == (band.gain < 0);
        const auto add = [&](const Analog& analog, double full) {
            const auto shelf = Matched::zeros_fitted(analog, x);
            const auto section = inverse ? shelf.inverse() : shelf;
            out.add(low ? section : section.scaled(band.gain < 0 ? 1 / full : full));
        };
        if (band.order == 1) add({{a, 1, 0}, {1 / a, 1, 0}}, a2);
        butterworth(band.order, band.q, [&](double middle) { add({{a2, middle * a, 1}, {1 / a2, middle / a, 1}}, a2 * a2); });
        break;
    }
    case Shape::low_cut:
        // The zeros stay at 0 Hz, so the slope holds all the way down.
        if (band.order == 1) out.add(Matched::poles_fitted({0, 1, 2}, std::numbers::pi * x, {{0, 1, 0}, {1, 1, 0}}, x));
        butterworth(band.order, band.q, [&](double middle) { out.add(Matched::poles_fitted({0, 0, 4}, std::numbers::pi * x * std::numbers::pi * x, {{0, 0, 1}, {1, middle, 1}}, x)); });
        break;
    case Shape::high_cut:
        if (band.order == 1) out.add(Matched::zeros_fitted({{1, 0, 0}, {1, 1, 0}}, x));
        butterworth(band.order, band.q, [&](double middle) { out.add(Matched::zeros_fitted({{1, 0, 0}, {1, middle, 1}}, x)); });
        break;
    case Shape::notch: {
        const auto half = std::numbers::pi / 2 * std::min(x, .98), sine = std::sin(half), cosine = std::cos(half);
        const auto low = 4 * sine * sine;
        out.add(Matched::poles_fitted({low, 0, 4 * cosine * cosine}, low, {{1, 0, 1}, {1, 1 / band.q, 1}}, std::min(x, .98)));
        break;
    }
    case Shape::tilt: {
        const auto shift = std::pow(tilt_ratio, -std::abs(band.gain) / (tilt_octaves * 20 * std::log10(2.)));
        const auto corner = [](int i) { return tilt_first * std::pow(tilt_ratio, i); };
        for (int i = 0; i + 1 < tilt_poles; i += 2) {
            // Zeros below their poles raise the treble. Frequencies in Hz, so the reference is one.
            const auto p = corner(i), q = corner(i + 1), z = p * shift, y = q * shift;
            const auto lift = Matched::zeros_fitted({{1, 1 / z + 1 / y, 1 / (z * y)}, {1, 1 / p + 1 / q, 1 / (p * q)}}, 2 / rate);
            out.add(band.gain < 0 ? lift.inverse() : lift);
        }
        const auto level = out.magnitude(place(std::min(band.frequency, .45 * rate), rate));
        out.list[0] = out.list[0].scaled(std::pow(10., band.gain / 20 * std::log2(std::min(band.frequency, .45 * rate) / band.frequency) / tilt_octaves) / level);
        break;
    }
    }
    return out;
}

} // namespace kj::native::eq
