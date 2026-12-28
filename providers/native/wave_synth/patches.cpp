#include "patches.hpp"

#include "patch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>

namespace kj::native::wave_synth_detail {
namespace {

// Choices of the descriptors, by the names that they show.
enum Wave { sine = 0, triangle = 1, saw = 2, pulse = 3, user = 4 };
enum Filter { filter_off = 0, low_12 = 1, low_24 = 2, band_12 = 3, high_12 = 4 };
enum Division { bars_4 = 0, bars_2 = 1, quarter = 7, eighth = 10 };
enum Source { env_2 = 1, env_3 = 2, lfo_1 = 3, lfo_2 = 4, velocity = 5, key = 6, random = 7, wheel = 8, pressure = 9 };
enum Target {
    to_pitch = 0, to_osc1_level = 4, to_osc2_level = 5, to_osc3_level = 6, to_osc1_shape = 7, to_osc2_shape = 8, to_osc3_shape = 9,
    to_detune = 10, to_pm_32 = 11, to_pm_31 = 12, to_pm_21 = 13, to_cutoff = 14, to_resonance = 15, to_pan = 16, to_amplitude = 17,
    to_lfo1_rate = 18
};
enum Mode { mono = 1, legato = 2 };

UserWave harmonics(std::initializer_list<double> amplitudes) {
    UserWave wave{};
    std::size_t k = 0;
    for (const double amplitude : amplitudes) wave.harmonics[k++].amplitude = amplitude;
    return wave;
}

// A saw whose spectrum has peaks around two harmonics, as a mouth shapes a voice.
UserWave formant(double first, double second, double width) {
    UserWave wave{};
    for (std::size_t k = 1; k <= 48; ++k) {
        const auto n = static_cast<double>(k);
        const auto peak = [&](double center) { return std::exp(-(n - center) * (n - center) / (2 * width * width)); };
        wave.harmonics[k - 1].amplitude = std::min(1.0, 0.25 / n + 0.8 * peak(first) + 0.45 * peak(second));
    }
    return wave;
}

// Partials that thin out towards the top. `slope` is the exponent and `stride` leaves out partials.
UserWave partials(double slope, std::size_t stride, std::size_t count) {
    UserWave wave{};
    for (std::size_t k = 1; k <= count; k += stride)
        wave.harmonics[k - 1] = {std::pow(static_cast<double>(k), -slope), static_cast<double>((k * k * 47) % 360)};
    return wave;
}

// A cycle drawn as points: straight lines between corners, as a hand draws it.
UserWave drawn(std::initializer_list<std::array<double, 2>> corners) {
    UserWave wave{};
    wave.form = UserWaveForm::points;
    for (std::size_t n = 0; n < user_wave_points; ++n) {
        const double at = static_cast<double>(n) / static_cast<double>(user_wave_points);
        for (auto corner = corners.begin(); corner + 1 != corners.end(); ++corner) {
            const auto& [from, low] = corner[0];
            const auto& [to, high] = corner[1];
            if (at < from || at >= to) continue;
            wave.points[n] = static_cast<std::int16_t>(std::lround((low + (high - low) * (at - from) / (to - from)) * user_wave_point_limit));
        }
    }
    return wave;
}

UserWaveBank bank(std::initializer_list<UserWave> waves) {
    UserWaveBank out{};
    out.count = waves.size();
    std::size_t i = 0;
    for (const auto& wave : waves) out.waves[i++] = wave;
    return out;
}

UserWaveBank vowel_waves() { return bank({formant(2, 7, 0.9), formant(4, 9, 1.2), formant(6, 11, 1.4), formant(3, 16, 1.6)}); }
UserWaveBank reed_waves() {
    return bank({harmonics({1, 0, 0.42, 0, 0.12}), harmonics({1, 0, 0.7, 0, 0.5, 0, 0.3, 0, 0.14}),
                 drawn({{0, 0}, {0.08, 1}, {0.42, 0.55}, {0.5, 0}, {0.58, -1}, {0.92, -0.55}, {1, 0}})});
}
UserWaveBank drift_waves() {
    return bank({partials(2.2, 1, 24), partials(1.3, 2, 40), partials(1.6, 3, 48), partials(1.0, 4, 64), partials(1.4, 1, 48),
                 partials(1.1, 5, 60), partials(1.5, 2, 64), partials(1.9, 1, 32)});
}
UserWaveBank breath_waves() {
    return bank({harmonics({1, 0.3, 0, 0.35, 0, 0, 0, 0.2}), harmonics({0.6, 0.5, 0, 0.5, 0, 0.25, 0, 0.4, 0, 0, 0, 0.12, 0, 0, 0, 0.18})});
}
UserWaveBank drawbar_waves() {
    return bank({harmonics({0.8, 1, 0.7, 0.45, 0, 0.2, 0, 0.3}), harmonics({0.7, 1, 0.55, 0.8, 0.3, 0.55, 0, 0.7, 0, 0.25, 0, 0.35, 0, 0, 0, 0.4})});
}
UserWaveBank bar_waves() { return bank({harmonics({1, 0, 0, 0.32, 0, 0, 0, 0, 0, 0.1}), harmonics({0.7, 0, 0, 0.8, 0, 0, 0, 0, 0, 0.6, 0, 0, 0, 0, 0, 0, 0.25})}); }

constexpr FactoryPatchValue round_bass[]{
    {"osc1-wave", triangle}, {"osc1-level", 85}, {"osc2-on", 1}, {"osc2-wave", saw}, {"osc2-level", 50}, {"osc2-fine", 4},
    {"sub-level", 60}, {"filter-type", low_24}, {"filter-cutoff", 380}, {"filter-resonance", 18}, {"filter-drive", 6}, {"filter-key", 40},
    {"filter-envelope", 30}, {"amp-decay", 500}, {"amp-sustain", 75}, {"amp-release", 90}, {"env2-attack", 0}, {"env2-decay", 260},
    {"env2-sustain", 15}, {"mod1-source", velocity}, {"mod1-target", to_cutoff}, {"mod1-amount", 15}, {"mod2-source", wheel},
    {"mod2-target", to_cutoff}, {"mod2-amount", 40}, {"play-mode", mono}, {"level", -15.9}};
constexpr FactoryPatchValue wide_bass[]{
    {"osc1-unison", 4}, {"osc1-detune", 26}, {"osc1-spread", 70}, {"osc1-free", 1}, {"osc2-on", 1}, {"osc2-unison", 3}, {"osc2-detune", 38},
    {"osc2-spread", 90}, {"osc2-level", 60}, {"osc2-free", 1}, {"sub-level", 70}, {"sub-direct", 1}, {"filter-type", low_24},
    {"filter-cutoff", 750}, {"filter-resonance", 22}, {"filter-drive", 8}, {"filter-key", 30}, {"amp-attack", 4}, {"amp-sustain", 90},
    {"amp-release", 140}, {"lfo1-rate", 0.35}, {"lfo1-scope", 1}, {"mod1-source", lfo_1}, {"mod1-target", to_cutoff}, {"mod1-amount", 14},
    {"mod2-source", wheel}, {"mod2-target", to_cutoff}, {"mod2-amount", 50}, {"mod3-source", wheel}, {"mod3-target", to_detune},
    {"mod3-amount", 25}, {"play-mode", legato}, {"glide", 70}, {"level", -17.3}};
constexpr FactoryPatchValue rubber_bass[]{
    {"osc1-wave", sine}, {"osc1-level", 90}, {"osc2-on", 1}, {"osc2-wave", sine}, {"osc2-level", 0}, {"osc3-on", 1}, {"osc3-wave", sine},
    {"osc3-coarse", 12}, {"osc3-level", 0}, {"pm-2-1", 6}, {"pm-3-1", 2}, {"sub-level", 35}, {"filter-type", filter_off}, {"amp-attack", 0.5},
    {"amp-decay", 900}, {"amp-sustain", 45}, {"amp-release", 110}, {"amp-velocity", 50}, {"env2-attack", 0}, {"env2-decay", 210},
    {"env2-sustain", 10}, {"env3-attack", 0}, {"env3-decay", 60}, {"env3-sustain", 0}, {"mod1-source", env_2}, {"mod1-target", to_pm_21},
    {"mod1-amount", 26}, {"mod2-source", env_3}, {"mod2-target", to_pm_31}, {"mod2-amount", 16}, {"mod3-source", velocity},
    {"mod3-target", to_pm_21}, {"mod3-amount", 8}, {"mod4-source", wheel}, {"mod4-target", to_pm_21}, {"mod4-amount", 30},
    {"play-mode", mono}, {"level", -12}};
constexpr FactoryPatchValue talking_bass[]{
    {"osc1-wave", user}, {"osc1-position", 35}, {"osc1-unison", 2}, {"osc1-detune", 14}, {"osc1-spread", 40}, {"sub-level", 65},
    {"sub-direct", 1}, {"filter-type", low_12}, {"filter-cutoff", 2600}, {"filter-resonance", 15}, {"filter-drive", 10}, {"amp-attack", 3},
    {"amp-sustain", 90}, {"amp-release", 90}, {"lfo1-wave", triangle}, {"lfo1-sync", 1}, {"lfo1-division", eighth}, {"lfo1-phase", 270},
    {"mod1-source", lfo_1}, {"mod1-target", to_osc1_shape}, {"mod1-amount", 32}, {"mod2-source", lfo_1}, {"mod2-target", to_cutoff},
    {"mod2-amount", 16}, {"mod3-source", wheel}, {"mod3-target", to_osc1_shape}, {"mod3-amount", 40}, {"play-mode", legato}, {"glide", 45},
    {"level", -15.8}};

constexpr FactoryPatchValue silk_lead[]{
    {"osc1-level", 75}, {"osc2-on", 1}, {"osc2-wave", pulse}, {"osc2-width", 38}, {"osc2-level", 60}, {"osc2-fine", 7}, {"osc3-on", 1},
    {"osc3-wave", triangle}, {"osc3-coarse", -12}, {"osc3-level", 50}, {"filter-type", low_24}, {"filter-cutoff", 2300},
    {"filter-resonance", 16}, {"filter-key", 60}, {"filter-envelope", 12}, {"filter-drive", 3}, {"amp-attack", 12}, {"amp-sustain", 88},
    {"amp-release", 220}, {"env2-attack", 5}, {"env2-decay", 700}, {"env2-sustain", 40}, {"lfo1-rate", 5.3}, {"lfo1-fade", 550},
    {"mod1-source", lfo_1}, {"mod1-target", to_pitch}, {"mod1-amount", 0.9}, {"mod2-source", wheel}, {"mod2-target", to_cutoff},
    {"mod2-amount", 35}, {"mod3-source", pressure}, {"mod3-target", to_cutoff}, {"mod3-amount", 25}, {"play-mode", legato}, {"glide", 60},
    {"level", -19.8}};
constexpr FactoryPatchValue bright_lead[]{
    {"osc1-unison", 7}, {"osc1-detune", 32}, {"osc1-spread", 80}, {"osc1-free", 1}, {"osc2-on", 1}, {"osc2-wave", pulse}, {"osc2-coarse", 12},
    {"osc2-level", 45}, {"osc2-unison", 3}, {"osc2-detune", 18}, {"osc2-spread", 60}, {"osc2-free", 1}, {"filter-type", low_12},
    {"filter-cutoff", 5200}, {"filter-resonance", 14}, {"filter-key", 50}, {"filter-envelope", 14}, {"amp-attack", 3}, {"amp-sustain", 85},
    {"amp-release", 260}, {"env2-attack", 0}, {"env2-decay", 350}, {"env2-sustain", 25}, {"lfo1-rate", 0.7}, {"mod1-source", lfo_1},
    {"mod1-target", to_osc2_shape}, {"mod1-amount", 40}, {"mod2-source", wheel}, {"mod2-target", to_detune}, {"mod2-amount", 40},
    {"mod3-source", wheel}, {"mod3-target", to_cutoff}, {"mod3-amount", 25}, {"level", -16.4}};
constexpr FactoryPatchValue reed_lead[]{
    {"osc1-wave", user}, {"osc1-position", 20}, {"osc1-level", 85}, {"osc2-on", 1}, {"osc2-wave", user}, {"osc2-position", 60},
    {"osc2-level", 45}, {"osc2-fine", -6}, {"noise-level", 12}, {"noise-color", 40}, {"filter-type", low_12}, {"filter-cutoff", 4200},
    {"filter-key", 70}, {"filter-resonance", 12}, {"amp-attack", 28}, {"amp-sustain", 85}, {"amp-release", 160}, {"env2-attack", 90},
    {"env2-decay", 600}, {"env2-sustain", 55}, {"lfo1-rate", 4.8}, {"lfo1-fade", 700}, {"mod1-source", env_2}, {"mod1-target", to_osc1_shape},
    {"mod1-amount", 25}, {"mod2-source", wheel}, {"mod2-target", to_osc1_shape}, {"mod2-amount", 60}, {"mod3-source", lfo_1},
    {"mod3-target", to_pitch}, {"mod3-amount", 0.7}, {"mod4-source", velocity}, {"mod4-target", to_osc1_shape}, {"mod4-amount", 15},
    {"play-mode", legato}, {"glide", 35}, {"level", -18.4}};
constexpr FactoryPatchValue wire_lead[]{
    {"osc1-wave", saw}, {"osc1-level", 80}, {"osc2-on", 1}, {"osc2-wave", sine}, {"osc2-coarse", 24}, {"osc2-level", 0}, {"osc3-on", 1},
    {"osc3-wave", sine}, {"osc3-coarse", 12}, {"osc3-fine", 3}, {"osc3-level", 40}, {"pm-2-1", 7}, {"filter-type", low_24},
    {"filter-cutoff", 1900}, {"filter-resonance", 42}, {"filter-key", 60}, {"filter-envelope", 26}, {"filter-drive", 9}, {"amp-attack", 1},
    {"amp-sustain", 80}, {"amp-release", 130}, {"env2-attack", 0}, {"env2-decay", 420}, {"env2-sustain", 20}, {"lfo1-rate", 5.8},
    {"lfo1-fade", 400}, {"mod1-source", wheel}, {"mod1-target", to_pm_21}, {"mod1-amount", 12}, {"mod2-source", env_2},
    {"mod2-target", to_pm_21}, {"mod2-amount", 12}, {"mod3-source", lfo_1}, {"mod3-target", to_pitch}, {"mod3-amount", 0.8},
    {"play-mode", mono}, {"glide", 55}, {"level", -22.3}};

constexpr FactoryPatchValue warm_pad[]{
    {"osc1-unison", 5}, {"osc1-detune", 18}, {"osc1-spread", 85}, {"osc1-free", 1}, {"osc2-on", 1}, {"osc2-unison", 4}, {"osc2-detune", 24},
    {"osc2-spread", 100}, {"osc2-free", 1}, {"osc2-coarse", -12}, {"osc2-level", 60}, {"filter-type", low_24}, {"filter-cutoff", 750},
    {"filter-resonance", 10}, {"filter-key", 50}, {"filter-envelope", 14}, {"amp-attack", 550}, {"amp-decay", 1500}, {"amp-sustain", 85},
    {"amp-release", 1600}, {"env2-attack", 1400}, {"env2-decay", 3000}, {"env2-sustain", 55}, {"lfo1-rate", 0.18}, {"lfo1-scope", 1},
    {"mod1-source", lfo_1}, {"mod1-target", to_cutoff}, {"mod1-amount", 8}, {"mod2-source", wheel}, {"mod2-target", to_cutoff},
    {"mod2-amount", 40}, {"level", -25.1}};
constexpr FactoryPatchValue drift_pad[]{
    {"osc1-wave", user}, {"osc1-unison", 4}, {"osc1-detune", 14}, {"osc1-spread", 100}, {"osc1-free", 1}, {"osc1-position", 45},
    {"osc2-on", 1}, {"osc2-wave", user}, {"osc2-unison", 3}, {"osc2-detune", 20}, {"osc2-spread", 80}, {"osc2-free", 1}, {"osc2-position", 60},
    {"osc2-coarse", 12}, {"osc2-level", 45}, {"filter-type", low_12}, {"filter-cutoff", 3600}, {"filter-key", 40}, {"amp-attack", 750},
    {"amp-sustain", 90}, {"amp-release", 1900}, {"lfo1-wave", triangle}, {"lfo1-sync", 1}, {"lfo1-division", bars_2}, {"lfo1-scope", 1},
    {"lfo2-rate", 0.13}, {"mod1-source", lfo_1}, {"mod1-target", to_osc1_shape}, {"mod1-amount", 42}, {"mod2-source", lfo_2},
    {"mod2-target", to_osc2_shape}, {"mod2-amount", 38}, {"mod3-source", random}, {"mod3-target", to_osc1_shape}, {"mod3-amount", 10},
    {"mod4-source", wheel}, {"mod4-target", to_cutoff}, {"mod4-amount", 35}, {"level", -27.6}};
constexpr FactoryPatchValue breath_pad[]{
    {"osc1-wave", user}, {"osc1-unison", 3}, {"osc1-detune", 16}, {"osc1-spread", 90}, {"osc1-free", 1}, {"osc1-level", 75}, {"osc2-on", 1},
    {"osc2-wave", triangle}, {"osc2-unison", 2}, {"osc2-detune", 9}, {"osc2-spread", 60}, {"osc2-level", 60}, {"noise-level", 24},
    {"noise-color", 25}, {"filter-type", band_12}, {"filter-cutoff", 1500}, {"filter-resonance", 8}, {"filter-key", 80}, {"amp-attack", 900},
    {"amp-sustain", 90}, {"amp-release", 2200}, {"env2-attack", 1800}, {"env2-sustain", 70}, {"lfo1-rate", 0.25}, {"lfo2-rate", 0.4},
    {"mod1-source", env_2}, {"mod1-target", to_osc1_shape}, {"mod1-amount", 70}, {"mod2-source", lfo_1}, {"mod2-target", to_pan},
    {"mod2-amount", 25}, {"mod3-source", lfo_2}, {"mod3-target", to_cutoff}, {"mod3-amount", 8}, {"mod4-source", wheel},
    {"mod4-target", to_cutoff}, {"mod4-amount", 15}, {"level", -21.7}};
constexpr FactoryPatchValue glass_pad[]{
    {"osc1-wave", sine}, {"osc1-unison", 3}, {"osc1-detune", 10}, {"osc1-spread", 90}, {"osc2-on", 1}, {"osc2-wave", sine},
    {"osc2-coarse", 24}, {"osc2-fine", 5}, {"osc2-level", 18}, {"osc3-on", 1}, {"osc3-wave", triangle}, {"osc3-fine", -4}, {"osc3-level", 45},
    {"pm-2-1", 9}, {"filter-type", low_12}, {"filter-cutoff", 7000}, {"amp-attack", 420}, {"amp-sustain", 85}, {"amp-release", 2400},
    {"lfo1-rate", 0.21}, {"env3-attack", 1200}, {"env3-decay", 4000}, {"env3-sustain", 30}, {"mod1-source", lfo_1}, {"mod1-target", to_pm_21},
    {"mod1-amount", 5}, {"mod2-source", env_3}, {"mod2-target", to_pm_21}, {"mod2-amount", 9}, {"mod3-source", wheel},
    {"mod3-target", to_pm_21}, {"mod3-amount", 22}, {"mod4-source", key}, {"mod4-target", to_pm_21}, {"mod4-amount", -8}, {"level", -29.2}};

constexpr FactoryPatchValue soft_keys[]{
    {"osc1-wave", sine}, {"osc1-level", 85}, {"osc2-on", 1}, {"osc2-wave", sine}, {"osc2-level", 0}, {"osc3-on", 1}, {"osc3-wave", sine},
    {"osc3-coarse", 46}, {"osc3-fine", -31}, {"osc3-level", 0}, {"pm-2-1", 3}, {"filter-type", filter_off}, {"amp-attack", 1},
    {"amp-decay", 2600}, {"amp-sustain", 15}, {"amp-release", 280}, {"amp-velocity", 75}, {"env2-attack", 0}, {"env2-decay", 900},
    {"env2-sustain", 10}, {"env3-attack", 0}, {"env3-decay", 130}, {"env3-sustain", 0}, {"lfo1-rate", 4.2}, {"lfo1-scope", 1},
    {"mod1-source", env_2}, {"mod1-target", to_pm_21}, {"mod1-amount", 9}, {"mod2-source", env_3}, {"mod2-target", to_pm_31},
    {"mod2-amount", 3}, {"mod3-source", velocity}, {"mod3-target", to_pm_21}, {"mod3-amount", 7}, {"mod4-source", lfo_1},
    {"mod4-target", to_pan}, {"mod4-amount", 28}, {"mod5-source", wheel}, {"mod5-target", to_pm_21}, {"mod5-amount", 15}, {"level", -20.7}};
constexpr FactoryPatchValue drawbar_keys[]{
    {"osc1-wave", user}, {"osc1-level", 85}, {"osc2-on", 1}, {"osc2-wave", user}, {"osc2-fine", 3}, {"osc2-position", 30}, {"osc2-level", 45},
    {"osc1-pan", -15}, {"osc2-pan", 25}, {"filter-type", low_12}, {"filter-cutoff", 6500}, {"filter-drive", 3}, {"amp-attack", 1.5},
    {"amp-sustain", 100}, {"amp-release", 45}, {"amp-velocity", 15}, {"env3-attack", 0}, {"env3-decay", 35}, {"env3-sustain", 0},
    {"noise-color", 30}, {"lfo1-rate", 1.1}, {"lfo1-scope", 1}, {"lfo2-rate", 6.2}, {"lfo2-scope", 1}, {"mod1-source", wheel},
    {"mod1-target", to_lfo1_rate}, {"mod1-amount", 62}, {"mod2-source", lfo_1}, {"mod2-target", to_pan}, {"mod2-amount", 30},
    {"mod3-source", lfo_1}, {"mod3-target", to_pitch}, {"mod3-amount", 0.35}, {"mod4-source", wheel}, {"mod4-target", to_osc1_shape},
    {"mod4-amount", 70}, {"mod5-source", env_3}, {"mod5-target", to_osc1_shape}, {"mod5-amount", 60}, {"level", -29.2}};
constexpr FactoryPatchValue short_pluck[]{
    {"osc1-unison", 2}, {"osc1-detune", 11}, {"osc1-spread", 70}, {"osc1-free", 1}, {"osc2-on", 1}, {"osc2-wave", pulse}, {"osc2-width", 30}, {"osc2-coarse", 12},
    {"osc2-level", 45}, {"osc2-free", 1}, {"filter-type", low_24}, {"filter-cutoff", 620}, {"filter-resonance", 20}, {"filter-key", 70}, {"filter-envelope", 32},
    {"amp-attack", 0.5}, {"amp-decay", 1100}, {"amp-sustain", 0}, {"amp-release", 420}, {"amp-velocity", 45}, {"env2-attack", 0}, {"env2-decay", 320},
    {"env2-sustain", 0}, {"mod1-source", velocity}, {"mod1-target", to_cutoff}, {"mod1-amount", 14}, {"mod2-source", random},
    {"mod2-target", to_pan}, {"mod2-amount", 25}, {"mod3-source", wheel}, {"mod3-target", to_cutoff}, {"mod3-amount", 40}, {"level", -14.1}};
constexpr FactoryPatchValue wooden_bars[]{
    {"osc1-wave", user}, {"osc1-level", 88}, {"osc2-on", 1}, {"osc2-wave", sine}, {"osc2-coarse", 39}, {"osc2-fine", 12}, {"osc2-level", 0},
    {"noise-level", 0}, {"filter-type", low_12}, {"filter-cutoff", 5200}, {"filter-key", 60}, {"amp-attack", 0}, {"amp-decay", 900},
    {"amp-sustain", 0}, {"amp-release", 420}, {"amp-velocity", 75}, {"env2-attack", 0}, {"env2-decay", 70}, {"env2-sustain", 0},
    {"env3-attack", 0}, {"env3-decay", 40}, {"env3-sustain", 0}, {"lfo1-rate", 5.5}, {"lfo1-scope", 1}, {"mod1-source", env_2},
    {"mod1-target", to_osc1_shape}, {"mod1-amount", 80}, {"mod2-source", env_3}, {"mod2-target", to_pm_21}, {"mod2-amount", 9},
    {"mod3-source", key}, {"mod3-target", to_pan}, {"mod3-amount", 45}, {"mod4-source", wheel}, {"mod4-target", to_osc1_shape},
    {"mod4-amount", 60}, {"level", -14.5}};

constexpr std::array patches{
    FactoryPatch{"Round Bass", round_bass}, FactoryPatch{"Wide Bass", wide_bass},
    FactoryPatch{"Rubber Bass", rubber_bass}, FactoryPatch{"Talking Bass", talking_bass, vowel_waves},
    FactoryPatch{"Silk Lead", silk_lead}, FactoryPatch{"Bright Lead", bright_lead},
    FactoryPatch{"Reed Lead", reed_lead, reed_waves}, FactoryPatch{"Wire Lead", wire_lead},
    FactoryPatch{"Warm Pad", warm_pad}, FactoryPatch{"Drift Pad", drift_pad, drift_waves},
    FactoryPatch{"Breath Pad", breath_pad, breath_waves}, FactoryPatch{"Glass Pad", glass_pad},
    FactoryPatch{"Soft Keys", soft_keys}, FactoryPatch{"Drawbar Keys", drawbar_keys, drawbar_waves},
    FactoryPatch{"Short Pluck", short_pluck}, FactoryPatch{"Wooden Bars", wooden_bars, bar_waves}};
static_assert(patches.size() == 16);

constexpr auto patch_choices = [] {
    std::array<ParameterChoice, patches.size()> choices{};
    for (std::size_t i = 0; i < patches.size(); ++i) choices[i] = {static_cast<std::int32_t>(i), patches[i].name};
    return choices;
}();
constexpr ParameterDescriptor load_arguments[]{
    {"patch", "Patch", "", ParameterKind::choice, 0, static_cast<double>(patches.size() - 1), 1, std::int32_t{0}, patch_choices,
     {}, {}, "Factory patch to load"}};

} // namespace

std::span<const FactoryPatch> factory_patches() noexcept { return patches; }

DeviceState factory_patch_state(const DeviceState& base, const FactoryPatch& patch) {
    DeviceState next = base;
    next.parameters.clear();
    for (const auto& descriptor : parameter_descriptors()) next.parameters.push_back({std::string(descriptor.id), descriptor.initial});
    for (const auto& [id, value] : patch.values) {
        const auto index = find_parameter_index(id);
        if (index >= parameter_count) throw Error(ErrorCode::invalid, "Unknown parameter in a factory patch: " + std::string(id));
        auto& target = next.parameters[index].value; // Still in descriptor order
        switch (parameter_descriptors()[index].kind) {
        case ParameterKind::boolean: target = value != 0; break;
        case ParameterKind::continuous: target = value; break;
        default: target = static_cast<std::int32_t>(value); break;
        }
    }
    std::ranges::sort(next.parameters, {}, &DeviceParameter::id);
    next.opaque = patch.waves ? encode_user_waves(patch.waves()) : DeviceBlob{};
    return next;
}

std::span<const ParameterDescriptor> load_patch_arguments() noexcept { return load_arguments; }

DeviceState load_patch(const DeviceOperationContext& context) {
    return factory_patch_state(context.state, patches[static_cast<std::size_t>(std::get<std::int32_t>(context.arguments[0].value))]);
}

} // namespace kj::native::wave_synth_detail
