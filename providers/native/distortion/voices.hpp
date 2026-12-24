#pragma once

#include "../dsp/dynamics.hpp"
#include "rates.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <random>
#include <span>
#include <utility>
#include <vector>

// The curves and styles of kj.distortion, shared by the audio thread, the automatic level and the `static-curve` query.
namespace kj::native::distorting {

enum class Style { clip, tube, overdrive, fuzz, high_gain, octave, fold };
inline constexpr std::size_t style_count = 7;
inline constexpr double most_drive = 60;

// ln cosh and its slope tanh, as cubic pieces between exact values.
class SoftTable {
public:
    SoftTable() {
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            const auto x = static_cast<double>(i) / density;
            nodes_[i] = {x + std::log1p(std::exp(-2 * x)) - std::numbers::ln2, std::tanh(x)};
        }
    }
    double integral(double size) const noexcept {
        const auto inside = std::min(size, end), place = inside * density; // A straight line follows the last piece.
        const auto i = static_cast<std::size_t>(static_cast<std::int64_t>(place));
        const auto t = place - static_cast<double>(i);
        const auto &a = nodes_[i], &b = nodes_[i + 1];
        const auto rise = b.sum - a.sum, from = a.slope / density - rise, to = rise - b.slope / density;
        return a.sum + t * (rise + (1 - t) * (from * (1 - t) + to * t)) + (size - inside);
    }

    // The exact slope of the pieces, so means over a short and a long step agree.
    double value(double x) const noexcept {
        const auto size = std::abs(x);
        if (size >= reach) return x < 0 ? -1 : 1;
        const auto place = size * density;
        const auto i = static_cast<std::size_t>(static_cast<std::int64_t>(place));
        const auto t = place - static_cast<double>(i);
        const auto &a = nodes_[i], &b = nodes_[i + 1];
        const auto rise = b.sum - a.sum, from = a.slope / density - rise, to = rise - b.slope / density;
        const auto slope = density * (rise + (1 - 2 * t) * (from * (1 - t) + to * t) + t * (1 - t) * (to - from));
        return x < 0 ? -slope : slope;
    }

private:
    static constexpr int reach = 19, density = 32;
    static constexpr double end = reach - 1e-9;
    struct Node { double sum, slope; };
    std::array<Node, reach * density + 1> nodes_;
};
inline const SoftTable& soft_table() noexcept { static const SoftTable table; return table; }

// f(x) = (1 - h) tanh(x) + h clamp(x, -1, 1)
class Curve {
public:
    explicit Curve(double hardness = 0) noexcept : hard_(hardness), table_(&soft_table()) {}
    double value(double x) const noexcept {
        const auto soft = table_->value(x);
        return soft + hard_ * (std::clamp(x, -1., 1.) - soft);
    }
    double integral(double x) const noexcept {
        const auto size = std::abs(x), soft = table_->integral(size), low = std::min(size, 1.);
        return soft + hard_ * (low * low / 2 + (size - low) - soft);
    }

private:
    double hard_;
    const SoftTable* table_;
};
// A triangle that reflects at -1 and 1.
struct Folder {
    // From -2 to 2, where 0 is the top of the triangle.
    static double place(double x) noexcept {
        const auto turns = (x + 1) / 4, whole = static_cast<double>(static_cast<std::int64_t>(turns));
        return 4 * (turns - whole + (whole > turns ? 1. : 0.)) - 2;
    }
    static double value(double x) noexcept { return 1 - std::abs(place(x)); }
    static double integral(double x) noexcept { const auto v = place(x); return v - v * std::abs(v) / 2; }
};
struct Rectifier {
    static double value(double x) noexcept { return std::abs(x); }
    static double integral(double x) noexcept { return x * std::abs(x) / 2; }
};

// Share of the way that a one-pole filter moves in one sample.
inline double pole(double rate, double frequency) noexcept { return 1 - std::exp(-2 * std::numbers::pi * frequency / rate); }

// The gains of the stages for a drive in decibels. Quiet sounds get the whole drive.
using Gains = std::array<double, 3>;
inline Gains stage_gains(Style style, double drive) noexcept {
    switch (style) {
    case Style::tube: return {dsp::amplitude(.6 * drive), dsp::amplitude(.4 * drive), 1};
    case Style::fuzz: return {dsp::amplitude(drive * 35 / 60), dsp::amplitude(drive * 25 / 60), 1};
    case Style::high_gain: { const auto each = dsp::amplitude(drive / 3); return {each, each, each}; }
    default: return {dsp::amplitude(drive), 1, 1};
    }
}
// The offset of the curve for `bias` from -1 to 1. Past 1 a hard curve is silent until the sound pushes it back: a gate.
inline double offset(double bias) noexcept { return 1.5 * bias; }
// The extra offset of a tube at a level.
inline double lean(double level) noexcept { return .6 * level / (1 + level); }
// Small fixed offsets give High Gain some even harmonics.
inline constexpr double first_offset = .15, second_offset = -.2;

// What a style does to a steady value, without its filters.
inline double at_rest(Style style, const Curve& curve, double bias, const Gains& gain, double x) noexcept {
    const auto bent = [&](double value, double around) { return curve.value(value + around) - curve.value(around); };
    const auto driven = gain[0] * x;
    switch (style) {
    case Style::clip: return bent(driven, bias);
    case Style::tube: return -bent(-gain[1] * bent(driven, bias + lean(std::abs(driven))), bias / 2);
    case Style::overdrive: return x + bent(driven, bias);
    case Style::fuzz: return bent(gain[1] * bent(driven, bias), bias / 2);
    case Style::high_gain: return bent(gain[2] * bent(gain[1] * bent(driven, bias + first_offset), second_offset - bias / 2), 0);
    case Style::octave: return bent(std::abs(driven), bias);
    case Style::fold: return Folder::value(driven + bias) - Folder::value(bias);
    }
    return x;
}

struct Poles {
    explicit Poles(double rate = 48'000) noexcept
        : coupling(pole(rate, 15)), miller(pole(rate, 10'000)), octave(pole(rate, 40)), drive_low(pole(rate, 720)), drive_high(pole(rate, 5'000)),
          fuzz_low{pole(rate, 55), pole(rate, 95)}, fuzz_high{pole(rate, 1'800), pole(rate, 1'200)},
          metal_low(pole(rate, 100)), metal_high(pole(rate, 8'000)) {}
    double coupling, miller, octave, drive_low, drive_high;
    std::array<double, 2> fuzz_low, fuzz_high;
    double metal_low, metal_high;
};

// The settings of one frame. Between frames they move in a straight line.
struct Control { Gains gain{1, 1, 1}; double bias{}; };

// The running state of one style for one channel. Curves use first-order antiderivative antialiasing: the mean of the curve
// between two samples instead of its value at one. `Smooth` false computes plain values, for levels at a low rate.
class Voice {
public:
    void clear() noexcept { *this = {}; }
    void rest() noexcept {
        for (auto* list : {&low_, &high_}) for (auto& value : *list) if (std::abs(value) < 1e-30) value = 0;
        if (level_ < 1e-30) level_ = 0;
    }

    // `in` and `out` hold the same number of samples for every frame. `last` is the setting before the first frame. `rise` and
    // `fall` are the shares of the way that the level of the tube moves per frame.
    template<bool Smooth>
    void run(Style style, const Curve& curve, const Poles& poles, const Control& last, std::span<const Control> frames,
             double rise, double fall, std::span<const double> in, std::span<double> out) noexcept {
        switch (style) {
        case Style::clip: return loop<Smooth, Style::clip>(curve, poles, last, frames, rise, fall, in, out);
        case Style::tube: return loop<Smooth, Style::tube>(curve, poles, last, frames, rise, fall, in, out);
        case Style::overdrive: return loop<Smooth, Style::overdrive>(curve, poles, last, frames, rise, fall, in, out);
        case Style::fuzz: return loop<Smooth, Style::fuzz>(curve, poles, last, frames, rise, fall, in, out);
        case Style::high_gain: return loop<Smooth, Style::high_gain>(curve, poles, last, frames, rise, fall, in, out);
        case Style::octave: return loop<Smooth, Style::octave>(curve, poles, last, frames, rise, fall, in, out);
        case Style::fold: return loop<Smooth, Style::fold>(curve, poles, last, frames, rise, fall, in, out);
        }
    }

private:
    struct Stage { double x{}, sum{}; };
    std::array<Stage, 3> stages_{};
    std::array<double, 3> low_{}, high_{}, before_{};
    double dry_{}, level_{}, lean_{};
    bool fresh_{true};

    template<bool Smooth, class Shape> static double bend(const Shape& shape, Stage& stage, double x) noexcept {
        if constexpr (!Smooth) return shape.value(x);
        else {
            const auto sum = shape.integral(x), step = x - stage.x;
            const auto y = std::abs(step) > 1e-5 ? (sum - stage.sum) / step : shape.value(x - step / 2);
            stage = {x, sum};
            return y;
        }
    }
    static double cut_low(double& state, double share, double x) noexcept { state += share * (x - state); return x - state; }
    static double cut_high(double& state, double share, double x) noexcept { return state += share * (x - state); }

    template<bool Smooth, Style Kind>
    void loop(const Curve& curve, const Poles& poles, const Control& last, std::span<const Control> frames, double rise, double fall,
              std::span<const double> in, std::span<double> out) noexcept {
        constexpr std::size_t curves = Kind == Style::high_gain ? 3 : Kind == Style::tube || Kind == Style::fuzz || Kind == Style::octave ? 2 : 1;
        const auto times = in.size() / frames.size();
        const auto part = 1 / static_cast<double>(times);
        // The hardness may have changed since the last call, so the stored integrals belong to another curve.
        if constexpr (Smooth) {
            if (std::exchange(fresh_, false)) {
                // Silence rests at the bias, not at zero.
                const auto first = last.bias + (Kind == Style::high_gain ? first_offset : 0);
                stages_[0].x = Kind == Style::octave ? 0 : first;
                stages_[1].x = Kind == Style::octave ? first : Kind == Style::high_gain ? second_offset - last.bias / 2 : last.bias / 2;
            }
            for (auto& stage : stages_) stage.sum = curve.integral(stage.x);
            if constexpr (Kind == Style::fold) stages_[0].sum = Folder::integral(stages_[0].x);
            if constexpr (Kind == Style::octave) stages_[0].sum = Rectifier::integral(stages_[0].x);
        }
        // The curve at the bias, which moves in a straight line over a frame like the bias itself.
        const auto still = [&](double at) {
            if constexpr (Kind == Style::fold) return Folder::value(at);
            else return curve.value(at + (Kind == Style::high_gain ? first_offset : 0));
        };
        const auto around = [](double at) { return Kind == Style::high_gain ? second_offset - at / 2 : at / 2; };
        auto now = last;
        auto rest = still(last.bias + lean_), second = around(last.bias), second_rest = curve.value(second);
        for (std::size_t f = 0; f < frames.size(); ++f) {
            const auto& goal = frames[f];
            const Gains step{(goal.gain[0] - now.gain[0]) * part, (goal.gain[1] - now.gain[1]) * part, (goal.gain[2] - now.gain[2]) * part};
            auto gain = now.gain;
            auto bias = now.bias + lean_;
            if constexpr (Kind == Style::tube) {
                double size = 0; // The mean, scaled to the peak of a sine. Peaks of single samples would add inharmonic tones.
                for (std::size_t n = 0; n < times; ++n) size += std::abs(in[f * times + n]);
                size *= goal.gain[0] * part * (std::numbers::pi / 2);
                level_ += (size - level_) * (size > level_ ? rise : fall);
                lean_ = lean(level_);
            }
            if (second != around(goal.bias)) second_rest = curve.value(second = around(goal.bias));
            const auto bias_step = (goal.bias + lean_ - bias) * part;
            const auto rest_next = bias_step == 0 ? rest : still(goal.bias + lean_);
            const auto rest_step = (rest_next - rest) * part;
            for (std::size_t n = f * times; n < (f + 1) * times; ++n) {
                const auto x = in[n];
                for (std::size_t s = 0; s < curves; ++s) gain[s] += step[s];
                bias += bias_step;
                rest += rest_step;
                const auto driven = gain[0] * x;
                double y;
                if constexpr (Kind == Style::clip) y = bend<Smooth>(curve, stages_[0], driven + bias) - rest;
                else if constexpr (Kind == Style::fold) y = bend<Smooth>(Folder{}, stages_[0], driven + bias) - rest;
                else if constexpr (Kind == Style::tube) {
                    const auto first = cut_high(high_[0], poles.miller, cut_low(low_[0], poles.coupling, bend<Smooth>(curve, stages_[0], driven + bias) - rest));
                    y = second_rest - bend<Smooth>(curve, stages_[1], second - gain[1] * first);
                } else if constexpr (Kind == Style::overdrive) {
                    const auto clipped = bend<Smooth>(curve, stages_[0], cut_low(low_[0], poles.drive_low, driven) + bias) - rest;
                    y = cut_high(high_[0], poles.drive_high, (Smooth ? (x + dry_) / 2 : x) + clipped);
                    dry_ = x;
                } else if constexpr (Kind == Style::fuzz) {
                    const auto into = cut_high(high_[0], poles.fuzz_high[0], cut_low(low_[0], poles.fuzz_low[0], driven));
                    const auto first = bend<Smooth>(curve, stages_[0], into + bias) - rest;
                    const auto next = cut_high(high_[1], poles.fuzz_high[1], cut_low(low_[1], poles.fuzz_low[1], gain[1] * first));
                    y = bend<Smooth>(curve, stages_[1], next + second) - second_rest;
                } else if constexpr (Kind == Style::high_gain) {
                    const auto first = bend<Smooth>(curve, stages_[0], driven + bias + first_offset) - rest;
                    const auto next = cut_high(high_[0], poles.metal_high, cut_low(low_[0], poles.metal_low, gain[1] * first));
                    const auto middle = bend<Smooth>(curve, stages_[1], next + second) - second_rest;
                    y = bend<Smooth>(curve, stages_[2], cut_high(high_[1], poles.metal_high, cut_low(low_[1], poles.metal_low, gain[2] * middle)));
                } else {
                    const auto up = cut_low(low_[0], poles.octave, bend<Smooth>(Rectifier{}, stages_[0], driven));
                    y = bend<Smooth>(curve, stages_[1], up + bias) - rest;
                }
                if constexpr (Smooth)
                    for (std::size_t a = curves; a < averages; ++a) {
                        const auto mean = (y + before_[a - 1]) / 2;
                        before_[a - 1] = y;
                        y = mean;
                    }
                out[n] = y;
            }
            now = goal;
            rest = rest_next;
        }
    }
};

// How much louder each style makes pink noise at -18 dBFS RMS, over drive, hardness and bias. It depends on settings only,
// so the automatic level never follows the sound.
class LevelTable {
public:
    static constexpr std::size_t drives = 13, hardnesses = 3, biases = 9;
    using Line = std::array<double, drives>; // Decibels over drive.

    LevelTable() : gains_(style_count * hardnesses * biases) {
        constexpr double rate = 48'000;
        constexpr std::size_t period = 4'096, lead = 1'024, chunk = 16, raise = 4;
        // Partials with the same power per octave, each with a whole number of cycles in the period.
        std::vector<double> noise(period), fine(period * raise);
        std::minstd_rand random(192);
        double last = 1.7, power = 0;
        for (double place = 2; place < 20'000 / rate * period; place *= 1.06) {
            const auto cycles = std::round(place);
            if (cycles <= last) continue;
            const auto size = std::sqrt(std::log(cycles / last));
            const auto phase = 2 * std::numbers::pi * static_cast<double>(random()) / std::minstd_rand::modulus;
            const auto turn = 2 * std::numbers::pi * cycles / period;
            const auto step = std::polar(1., turn / raise);
            auto wave = std::polar(size, phase);
            for (auto& x : fine) { x += wave.imag(); wave *= step; }
            last = cycles;
            power += size * size / 2;
        }
        const auto scale = dsp::amplitude(-18) / std::sqrt(power);
        for (auto& x : fine) x *= scale;
        for (std::size_t n = 0; n < period; ++n) noise[n] = fine[n * raise];

        const Poles poles(rate);
        const auto rise = 1 - dsp::keep(rate / chunk, .002), fall = 1 - dsp::keep(rate / chunk, .060);
        std::array<double, chunk> out{};
        for (std::size_t s = 0; s < style_count; ++s) {
            if (static_cast<Style>(s) == Style::fold) continue;
            for (std::size_t h = 0; h < hardnesses; ++h)
                for (std::size_t b = 0; b < biases; ++b)
                    for (std::size_t d = 0; d < drives; ++d) {
                        const auto style = static_cast<Style>(s);
                        const Control control{stage_gains(style, most_drive * static_cast<double>(d) / (drives - 1)),
                                              offset(2. * static_cast<double>(b) / (biases - 1) - 1)};
                        const Curve curve(static_cast<double>(h) / (hardnesses - 1));
                        Voice voice;
                        double sum = 0, squares = 0;
                        for (std::size_t n = 0; n < lead + period; n += chunk) {
                            const auto in = std::span<const double>(noise).subspan((n + period - lead) % period, chunk);
                            voice.run<false>(style, curve, poles, control, {&control, 1}, rise, fall, in, out);
                            if (n >= lead) for (const auto y : out) { sum += y; squares += y * y; }
                        }
                        sum /= period;
                        const auto left = std::max(1e-12, squares / period - sum * sum); // The device removes the constant part.
                        gains_[at(s, h, b)][d] = 10 * std::log10(left) + 18;
                    }
        }
        fold(fine);
    }
    // The gain over drive for one style, `hardness` from 0 to 1 and `bias` from -1 to 1.
    Line line(Style style, double hardness, double bias) const noexcept {
        const auto across = hardness * (hardnesses - 1), along = (bias + 1) / 2 * (biases - 1);
        const auto h = std::min(static_cast<std::size_t>(across), hardnesses - 2), b = std::min(static_cast<std::size_t>(along), biases - 2);
        const auto x = across - static_cast<double>(h), y = along - static_cast<double>(b);
        const auto s = static_cast<std::size_t>(style);
        Line out;
        for (std::size_t d = 0; d < drives; ++d)
            out[d] = (1 - x) * ((1 - y) * gains_[at(s, h, b)][d] + y * gains_[at(s, h, b + 1)][d]) +
                     x * ((1 - y) * gains_[at(s, h + 1, b)][d] + y * gains_[at(s, h + 1, b + 1)][d]);
        return out;
    }
    // The correction in decibels at a drive. Gated settings make the reference quiet, but another sound
    // can still reach full scale, so the correction raises by 6 dB at most.
    static double correction(const Line& line, double drive) noexcept {
        const auto place = std::clamp(drive / most_drive, 0., 1.) * (drives - 1);
        const auto d = std::min(static_cast<std::size_t>(place), drives - 2);
        const auto t = place - static_cast<double>(d);
        return std::min(6., -((1 - t) * line[d] + t * line[d + 1]));
    }

private:
    // Folding at high drive moves most of the power over the audible range, so only what the device lets through counts.
    void fold(std::span<const double> noise) {
        const Curve curve;
        std::vector<double> out(noise.size());
        for (std::size_t b = 0; b <= biases / 2; ++b)
            for (std::size_t d = 0; d < drives; ++d) {
                const Control control{stage_gains(Style::fold, most_drive * static_cast<double>(d) / (drives - 1)),
                                      offset(2. * static_cast<double>(b) / (biases - 1) - 1)};
                Voice voice;
                Rates rates;
                Treble treble;
                treble.design(4);
                double sum = 0, squares = 0;
                voice.run<true>(Style::fold, curve, Poles{}, control, {&control, 1}, 0, 0, noise, out);
                constexpr std::size_t frames = Rates::limit;
                std::array<float, 4 * frames> high;
                std::array<float, frames> low;
                for (std::size_t at = 0; at < out.size(); at += high.size()) {
                    for (std::size_t n = 0; n < high.size(); ++n) high[n] = static_cast<float>(out[at + n]);
                    rates.down(4, high, low);
                    for (auto x : low) {
                        const double y = treble.push(x);
                        sum += y;
                        squares += y * y;
                    }
                }
                const auto size = static_cast<double>(out.size() / 4), mean = sum / size;
                const auto gain = 10 * std::log10(std::max(1e-12, squares / size - mean * mean)) + 18;
                for (std::size_t h = 0; h < hardnesses; ++h)
                    for (const auto side : {b, biases - 1 - b}) gains_[at(static_cast<std::size_t>(Style::fold), h, side)][d] = gain;
            }
    }
    static constexpr std::size_t at(std::size_t s, std::size_t h, std::size_t b) noexcept { return (s * hardnesses + h) * biases + b; }
    std::vector<Line> gains_;
};
inline const LevelTable& level_table() { static const LevelTable table; return table; }

} // namespace kj::native::distorting
