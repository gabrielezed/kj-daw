#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>

// Second-order digital filters whose magnitude follows an analog filter up to the top of the audible band, where the bilinear
// transform squeezes it. After M. Vicanek, "Matched Second Order Digital Filters" (2016): the poles come from the analog ones
// and the zeros from the magnitude. Vicanek solves for three frequencies. Here a least-squares fit over fourteen frequencies
// halves the largest error, has no choice of frequencies that could jump, and always has a solution.
namespace kj::native::dsp {

// A real polynomial of the second order in 1/z, written after the substitution 1/z = (1 - t) / (1 + t) as
// high * t^2 + 2 * middle * t + low. `low` is its value at 0 Hz and `high` its value at half the sample rate. All its roots lie
// inside the unit circle exactly when the three numbers are positive.
struct Quadratic {
    double low{1}, middle{1}, high{1};
    // `t` is tan(w / 2) at the angular frequency w.
    std::complex<double> at(double t) const noexcept { return {low - high * t * t, 2 * middle * t}; }
};

// A filter section and its analog prototype share this shape: numerator over denominator.
struct Section {
    Quadratic zeros{}, poles{};
    std::complex<double> response(double t) const noexcept { return zeros.at(t) / poles.at(t); }
    double power(double t) const noexcept { return std::norm(zeros.at(t)) / std::norm(poles.at(t)); }
    Section inverse() const noexcept { return {poles, zeros}; }
    Section scaled(double gain) const noexcept {
        return {{zeros.low * gain, zeros.middle * gain, zeros.high * gain}, poles};
    }
};

// s^2 * high + s * middle + low, with s in units of the band's frequency.
struct AnalogQuadratic {
    double low, middle, high;
    double power(double square) const noexcept { // At the squared relative frequency.
        const auto real = low - high * square;
        return real * real + middle * middle * square;
    }
};
struct Analog {
    AnalogQuadratic zeros, poles;
    double power(double square) const noexcept { return zeros.power(square) / poles.power(square); }
};

class Matched {
public:
    // Digital filter for `analog` at `x`, the band's frequency over half the sample rate.
    static Section zeros_fitted(const Analog& analog, double x) noexcept {
        const auto poles = placed(analog.poles, x);
        const auto low = poles.low * std::sqrt(analog.power(0));
        return {fitted(analog, poles, low, x, [&](double square) { const auto power = analog.power(square); return std::array{power, power}; }), poles};
    }
    // The same for a filter with zeros on the frequency axis: these are given, and the poles follow from the magnitude. `low` is
    // the value of the poles at 0 Hz.
    static Section poles_fitted(const Quadratic& zeros, double low, const Analog& analog, double x) noexcept {
        return {zeros, fitted(analog, zeros, low, x, [&](double square) { const auto power = analog.power(square); return std::array{1 / power, power}; })};
    }

    // Poles where a sampled impulse response of the analog filter has them.
    static Quadratic placed(const AnalogQuadratic& analog, double x) noexcept {
        if (analog.high == 0) { // One pole. The second factor of the quadratic is t + 1, a pole at zero.
            const auto pole = -std::expm1(-analog.low / analog.middle * std::numbers::pi * x);
            return {pole, 1, 2 - pole};
        }
        const auto natural = std::sqrt(analog.low / analog.high), w = natural * std::numbers::pi * x;
        const auto damping = analog.middle / (2 * std::sqrt(analog.low * analog.high));
        if (damping >= 1) {
            const auto root = damping + std::sqrt(damping * damping - 1);
            const auto slow = -std::expm1(-w / root), fast = -std::expm1(-w * root); // One minus each pole.
            return {slow * fast, slow + fast - slow * fast, (2 - slow) * (2 - fast)};
        }
        // Above half the sample rate the angle stays there: a folded pole would stand in the audible band.
        const auto angle = std::min(std::sqrt(1 - damping * damping) * w, std::numbers::pi);
        const auto less = -std::expm1(-damping * w), radius = 1 - less, half = std::sin(angle / 2);
        const auto turn = 4 * radius * half * half;
        return {less * less + turn, less * (2 - less), (2 - less) * (2 - less) - turn};
    }

private:
    // The squared magnitude of a quadratic is a weighted sum of these three functions of the frequency. Its weights are of the
    // same order at any frequency of the band, so low bands lose no digits.
    struct Point { double square; std::array<double, 3> phi; };
    static Point point(double share) noexcept { // `share` of half the sample rate.
        const auto sine = std::sin(std::numbers::pi / 2 * share), high = sine * sine, low = 1 - high;
        return {share * share, {low * low, high * high, low * high}};
    }
    // Ten fixed frequencies, denser towards 20 kHz at 44.1 kHz, and four around the band.
    static constexpr std::size_t fixed = 10;
    static constexpr double top = .907;
    static const std::array<Point, fixed>& points() noexcept {
        static const auto list = [] {
            std::array<Point, fixed> made{};
            for (std::size_t i = 0; i < fixed; ++i)
                made[i] = point(top * std::sin(std::numbers::pi / 2 * static_cast<double>(i + 1) / static_cast<double>(fixed)));
            return made;
        }();
        return list;
    }
    template<class Use> static void each(const Analog& analog, double x, Use use) noexcept {
        for (const auto& fixed_point : points()) use(fixed_point);
        // The own frequencies of the poles and the zeros, where a narrow resonance stands. They differ in a shelf.
        const auto pole = natural(analog.poles), zero = natural(analog.zeros);
        for (const auto near : {.8, 1.25, pole, zero}) use(point(std::min(near * x, top)));
    }
    static double natural(const AnalogQuadratic& q) noexcept { return q.low > 0 && q.high > 0 ? std::sqrt(q.low / q.high) : 1; }
    static std::array<double, 3> squares(const Quadratic& q) noexcept {
        return {q.low * q.low, q.high * q.high, 4 * q.middle * q.middle - 2 * q.low * q.high};
    }
    // The minimum-phase quadratic with these squares, the first already as its root. A negative one has no solution, so the nearest filter that exists stands in.
    static Quadratic factor(double low, double high, double cross) noexcept {
        Quadratic result{low, 0, std::sqrt(std::max(high, 0.))};
        const auto both = result.low * result.high;
        result.middle = std::sqrt(std::max(cross + 2 * both, 1e-6 * both)) / 2;
        return result;
    }
    // The quadratic with the value `low` at 0 Hz whose squared magnitude over that of `other` comes closest to `ratio`, which
    // returns the wanted value and the gain of the whole filter there. What a filter removes counts less.
    template<class Ratio> static Quadratic fitted(const Analog& analog, const Quadratic& other, double low, double x, Ratio ratio) noexcept {
        const auto known = squares(other);
        const auto start = low * low;
        double aa = 0, ab = 0, bb = 0, ay = 0, by = 0;
        each(analog, x, [&](const Point& point) {
            const auto [share, power] = ratio(point.square / (x * x));
            const auto wanted = share * (known[0] * point.phi[0] + known[1] * point.phi[1] + known[2] * point.phi[2]);
            if (!(wanted > 0) || !std::isfinite(wanted)) return;
            const auto a = point.phi[1] / wanted, b = point.phi[2] / wanted, y = 1 - start * point.phi[0] / wanted, weight = std::min(1., power);
            aa += weight * a * a;
            ab += weight * a * b;
            bb += weight * b * b;
            ay += weight * a * y;
            by += weight * b * y;
        });
        const auto d = aa * bb - ab * ab;
        return factor(low, (ay * bb - by * ab) / d, (by * aa - ay * ab) / d);
    }
};

} // namespace kj::native::dsp
