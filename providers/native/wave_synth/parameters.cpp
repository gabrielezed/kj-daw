#include "patch.hpp"
#include "user_waves.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <string>
#include <vector>

namespace kj::native::wave_synth_detail {
namespace {

using enum ParameterKind;

constexpr std::array wave_choices{
    ParameterChoice{0, "Sine"},
    ParameterChoice{1, "Triangle"},
    ParameterChoice{2, "Saw"},
    ParameterChoice{3, "Pulse"},
    ParameterChoice{4, "User"},
};

constexpr std::array sub_wave_choices{
    ParameterChoice{0, "Sine"},
    ParameterChoice{1, "Square"},
};

constexpr std::array sub_octave_choices{
    ParameterChoice{-1, "-1 oct"},
    ParameterChoice{-2, "-2 oct"},
};

constexpr std::array filter_type_choices{
    ParameterChoice{0, "Off"},
    ParameterChoice{1, "Low 12"},
    ParameterChoice{2, "Low 24"},
    ParameterChoice{3, "Band 12"},
    ParameterChoice{4, "High 12"},
    ParameterChoice{5, "Notch"},
};

constexpr std::array lfo_wave_choices{
    ParameterChoice{0, "Sine"},
    ParameterChoice{1, "Triangle"},
    ParameterChoice{2, "Ramp up"},
    ParameterChoice{3, "Ramp down"},
    ParameterChoice{4, "Square"},
    ParameterChoice{5, "Random"},
};

constexpr std::array lfo_division_choices{
    ParameterChoice{0, "4 bars"},
    ParameterChoice{1, "2 bars"},
    ParameterChoice{2, "1 bar"},
    ParameterChoice{3, "1/2."},
    ParameterChoice{4, "1/2"},
    ParameterChoice{5, "1/4."},
    ParameterChoice{6, "1/2T"},
    ParameterChoice{7, "1/4"},
    ParameterChoice{8, "1/8."},
    ParameterChoice{9, "1/4T"},
    ParameterChoice{10, "1/8"},
    ParameterChoice{11, "1/16."},
    ParameterChoice{12, "1/8T"},
    ParameterChoice{13, "1/16"},
    ParameterChoice{14, "1/32."},
    ParameterChoice{15, "1/16T"},
    ParameterChoice{16, "1/32"},
    ParameterChoice{17, "1/32T"},
};

constexpr std::array lfo_scope_choices{
    ParameterChoice{0, "Per note"},
    ParameterChoice{1, "Shared"},
};

constexpr std::array mod_source_choices{
    ParameterChoice{0, "Off"},
    ParameterChoice{1, "Env 2"},
    ParameterChoice{2, "Env 3"},
    ParameterChoice{3, "LFO 1"},
    ParameterChoice{4, "LFO 2"},
    ParameterChoice{5, "Velocity"},
    ParameterChoice{6, "Key"},
    ParameterChoice{7, "Random"},
    ParameterChoice{8, "Mod Wheel"},
    ParameterChoice{9, "Pressure"},
};

constexpr std::array mod_target_choices{
    ParameterChoice{0, "All pitch"},
    ParameterChoice{1, "Osc 1 pitch"},
    ParameterChoice{2, "Osc 2 pitch"},
    ParameterChoice{3, "Osc 3 pitch"},
    ParameterChoice{4, "Osc 1 level"},
    ParameterChoice{5, "Osc 2 level"},
    ParameterChoice{6, "Osc 3 level"},
    ParameterChoice{7, "Osc 1 shape"},
    ParameterChoice{8, "Osc 2 shape"},
    ParameterChoice{9, "Osc 3 shape"},
    ParameterChoice{10, "All detune"},
    ParameterChoice{11, "PM 3 to 2"},
    ParameterChoice{12, "PM 3 to 1"},
    ParameterChoice{13, "PM 2 to 1"},
    ParameterChoice{14, "Filter cutoff"},
    ParameterChoice{15, "Filter resonance"},
    ParameterChoice{16, "Pan"},
    ParameterChoice{17, "Amplitude"},
    ParameterChoice{18, "LFO 1 rate"},
    ParameterChoice{19, "LFO 2 rate"},
};

constexpr std::array play_mode_choices{
    ParameterChoice{0, "Poly"},
    ParameterChoice{1, "Mono"},
    ParameterChoice{2, "Legato"},
};

constexpr std::int32_t val_0[]{0};
constexpr std::int32_t val_1[]{1};
constexpr std::int32_t val_pulse[]{3};
constexpr std::int32_t val_user[]{4};
constexpr std::int32_t val_unison_multi[]{2, 3, 4, 5, 6, 7, 8};
constexpr std::int32_t val_filter_active[]{1, 2, 3, 4, 5};
constexpr std::int32_t val_mod_active[]{1, 2, 3, 4, 5, 6, 7, 8, 9};
constexpr std::int32_t val_mono_legato[]{1, 2};

struct ParameterTable {
    std::deque<std::string> strings;
    std::deque<std::vector<ParameterCondition>> conditions;
    std::vector<ParameterDescriptor> descriptors;

    std::string_view intern(std::string text) {
        strings.push_back(std::move(text));
        return strings.back();
    }

    std::span<const ParameterCondition> cond(std::initializer_list<ParameterCondition> items) {
        conditions.emplace_back(items);
        return conditions.back();
    }

    void add(std::string id, std::string label, std::string_view unit, ParameterKind kind,
             double minimum, double maximum, double step, ParameterValue initial,
             std::span<const ParameterChoice> choices, std::string_view group,
             std::string description, std::span<const ParameterCondition> active_when = {},
             bool automatable = true, ParameterScale scale = ParameterScale::linear) {
        const bool can_automate = (kind == continuous) && automatable;
        descriptors.push_back(ParameterDescriptor{
            intern(std::move(id)),
            intern(std::move(label)),
            unit,
            kind,
            minimum,
            maximum,
            step,
            initial,
            choices,
            {},
            group,
            intern(std::move(description)),
            active_when,
            {},
            can_automate,
            kind == continuous || kind == integer ? scale : ParameterScale::normalized,
        });
    }
};

void append_oscillator(ParameterTable& t, int index) {
    const std::string num = std::to_string(index);
    const std::string pfx = "osc" + num + "-";
    const std::string_view group = t.intern("Osc " + num);
    const std::string_view on_id = t.intern(pfx + "on");
    const std::string_view wave_id = t.intern(pfx + "wave");
    const std::string_view unison_id = t.intern(pfx + "unison");
    const std::string_view free_id = t.intern(pfx + "free");

    const auto when_on = t.cond({{on_id, val_1}});
    const auto when_pulse = t.cond({{on_id, val_1}, {wave_id, val_pulse}});
    const auto when_user = t.cond({{on_id, val_1}, {wave_id, val_user}});
    const auto when_unison = t.cond({{on_id, val_1}, {unison_id, val_unison_multi}});
    const auto when_fixed_phase = t.cond({{on_id, val_1}, {free_id, val_0}});

    t.add(pfx + "on", "Osc " + num + " On", "", boolean, 0, 1, 1, index == 1, {}, group,
          "Enables oscillator " + num + "; disabled oscillators use no CPU", {}, false);
    t.add(pfx + "wave", "Osc " + num + " Wave", "", choice, 0, 4, 1, std::int32_t{2}, wave_choices, group,
          "Waveform shape of oscillator " + num + ": sine, triangle, saw, pulse or user", when_on, false);
    t.add(pfx + "width", "Osc " + num + " Width", "%", continuous, 1, 99, 0.1, 50.0, {}, group,
          "Pulse duty cycle of oscillator " + num + ", active for the Pulse waveform", when_pulse);
    t.add(pfx + "position", "Osc " + num + " Position", "%", continuous, 0, 100, 0.1, 0.0, {}, group,
          "Morph position across user waves for oscillator " + num, when_user);
    t.add(pfx + "coarse", "Osc " + num + " Coarse", "st", integer, -48, 48, 1, std::int32_t{0}, {}, group,
          "Coarse pitch offset of oscillator " + num + " in semitones", when_on, false);
    t.add(pfx + "fine", "Osc " + num + " Fine", "ct", continuous, -100, 100, 0.1, 0.0, {}, group,
          "Fine pitch offset of oscillator " + num + " in cents", when_on);
    t.add(pfx + "level", "Osc " + num + " Level", "%", continuous, 0, 100, 0.1, 80.0, {}, group,
          "Output level of oscillator " + num + " with quadratic amplitude response", when_on);
    t.add(pfx + "pan", "Osc " + num + " Pan", "", continuous, -100, 100, 0.1, 0.0, {}, group,
          "Constant-power stereo pan of oscillator " + num + " from left (-100) to right (100)", when_on);
    t.add(pfx + "unison", "Osc " + num + " Unison", "", integer, 1, 8, 1, std::int32_t{1}, {}, group,
          "Number of stacked unison voices for oscillator " + num, when_on, false);
    t.add(pfx + "detune", "Osc " + num + " Detune", "ct", continuous, 0, 100, 0.1, 12.0, {}, group,
          "Total pitch spread in cents between the outer unison copies of oscillator " + num, when_unison, true, ParameterScale::quadratic);
    t.add(pfx + "spread", "Osc " + num + " Spread", "%", continuous, 0, 100, 0.1, 50.0, {}, group,
          "Stereo width of the unison copies of oscillator " + num, when_unison);
    t.add(pfx + "phase", "Osc " + num + " Phase", "deg", continuous, 0, 360, 0.1, 0.0, {}, group,
          "Initial cycle phase of oscillator " + num + " in degrees at note-on", when_fixed_phase);
    t.add(pfx + "free", "Osc " + num + " Free Phase", "", boolean, 0, 1, 1, false, {}, group,
          "Uses a deterministic random start phase per copy for oscillator " + num, when_on, false);
}

void append_envelope(ParameterTable& t, std::string_view prefix, std::string_view group, std::string_view title) {
    const std::string pfx = std::string(prefix) + "-";
    const std::string label_pfx = std::string(title) + " ";
    t.add(pfx + "attack", label_pfx + "Attack", "ms", continuous, 0, 10000, 0.1, 2.0, {}, group,
          "Exponential attack time of " + std::string(title) + " after note-on", {}, true, ParameterScale::quadratic);
    t.add(pfx + "decay", label_pfx + "Decay", "ms", continuous, 0, 10000, 0.1, 300.0, {}, group,
          "Exponential decay time of " + std::string(title) + " from peak to sustain", {}, true, ParameterScale::quadratic);
    t.add(pfx + "sustain", label_pfx + "Sustain", "%", continuous, 0, 100, 0.1, 80.0, {}, group,
          "Sustained level of " + std::string(title) + " held after decay");
    t.add(pfx + "release", label_pfx + "Release", "ms", continuous, 0, 10000, 0.1, 200.0, {}, group,
          "Exponential release time of " + std::string(title) + " to silence after note-off", {}, false, ParameterScale::quadratic);
}

void append_lfo(ParameterTable& t, int index) {
    const std::string num = std::to_string(index);
    const std::string pfx = "lfo" + num + "-";
    const std::string_view group = t.intern("LFO " + num);
    const std::string_view sync_id = t.intern(pfx + "sync");
    const std::string_view scope_id = t.intern(pfx + "scope");

    const auto when_free = t.cond({{sync_id, val_0}});
    const auto when_synced = t.cond({{sync_id, val_1}});
    const auto when_per_note = t.cond({{scope_id, val_0}});

    t.add(pfx + "wave", "LFO " + num + " Wave", "", choice, 0, 5, 1, std::int32_t{0}, lfo_wave_choices, group,
          "Waveform shape of LFO " + num + ": sine, triangle, ramp up, ramp down, square or random", {}, false);
    t.add(pfx + "sync", "LFO " + num + " Sync", "", boolean, 0, 1, 1, false, {}, group,
          "Locks LFO " + num + " rate to musical tempo divisions instead of hertz", {}, false);
    t.add(pfx + "rate", "LFO " + num + " Rate", "Hz", continuous, 0.01, 40.0, 0.01, 2.0, {}, group,
          "Free-running frequency of LFO " + num + " in hertz", when_free, true, ParameterScale::logarithmic);
    t.add(pfx + "division", "LFO " + num + " Division", "", choice, 0, 17, 1, std::int32_t{7}, lfo_division_choices, group,
          "Tempo-synced musical cycle length of LFO " + num, when_synced, false);
    t.add(pfx + "scope", "LFO " + num + " Scope", "", choice, 0, 1, 1, std::int32_t{0}, lfo_scope_choices, group,
          "Whether LFO " + num + " restarts per note or runs shared across all voices", {}, false);
    t.add(pfx + "phase", "LFO " + num + " Phase", "deg", continuous, 0, 360, 0.1, 0.0, {}, group,
          "Phase offset of LFO " + num + " in degrees");
    t.add(pfx + "fade", "LFO " + num + " Fade", "ms", continuous, 0, 5000, 0.1, 0.0, {}, group,
          "Fade-in duration of LFO " + num + " after note-on in per-note scope", when_per_note, true, ParameterScale::quadratic);
}

void append_mod_slot(ParameterTable& t, int index) {
    const std::string num = std::to_string(index);
    const std::string pfx = "mod" + num + "-";
    const std::string_view group = "Matrix";
    const std::string_view source_id = t.intern(pfx + "source");
    const auto when_active = t.cond({{source_id, val_mod_active}});

    t.add(pfx + "source", "Mod " + num + " Source", "", choice, 0, 9, 1, std::int32_t{0}, mod_source_choices, group,
          "Modulation source for matrix slot " + num, {}, false);
    t.add(pfx + "target", "Mod " + num + " Target", "", choice, 0, 19, 1, std::int32_t{14}, mod_target_choices, group,
          "Destination parameter modulated by matrix slot " + num, when_active, false);
    t.add(pfx + "amount", "Mod " + num + " Amount", "%", continuous, -100, 100, 0.1, 0.0, {}, group,
          "Bipolar modulation depth of matrix slot " + num, when_active);
}

ParameterTable build_table() {
    ParameterTable t;
    t.descriptors.reserve(parameter_count);

    // Osc 1-3 (39 parameters)
    for (int i = 1; i <= 3; ++i) append_oscillator(t, i);

    // Phase mod (3 parameters)
    const auto when_pm_3_2 = t.cond({{"osc3-on", val_1}, {"osc2-on", val_1}});
    const auto when_pm_3_1 = t.cond({{"osc3-on", val_1}, {"osc1-on", val_1}});
    const auto when_pm_2_1 = t.cond({{"osc2-on", val_1}, {"osc1-on", val_1}});
    t.add("pm-3-2", "PM 3 to 2", "%", continuous, 0, 100, 0.1, 0.0, {}, "Phase Mod",
          "Phase modulation depth from oscillator 3 to oscillator 2, up to 2 cycles peak", when_pm_3_2);
    t.add("pm-3-1", "PM 3 to 1", "%", continuous, 0, 100, 0.1, 0.0, {}, "Phase Mod",
          "Phase modulation depth from oscillator 3 to oscillator 1, up to 2 cycles peak", when_pm_3_1);
    t.add("pm-2-1", "PM 2 to 1", "%", continuous, 0, 100, 0.1, 0.0, {}, "Phase Mod",
          "Phase modulation depth from oscillator 2 to oscillator 1, up to 2 cycles peak", when_pm_2_1);

    // Sub, noise (6 parameters)
    t.add("sub-level", "Sub Level", "%", continuous, 0, 100, 0.1, 0.0, {}, "Sub and Noise",
          "Output level of the mono sub oscillator with quadratic amplitude response");
    t.add("sub-wave", "Sub Wave", "", choice, 0, 1, 1, std::int32_t{0}, sub_wave_choices, "Sub and Noise",
          "Waveform of the sub oscillator: sine or square", {}, false);
    t.add("sub-octave", "Sub Octave", "oct", choice, -2, -1, 1, std::int32_t{-1}, sub_octave_choices, "Sub and Noise",
          "Pitch offset of the sub oscillator in octaves below the note", {}, false);
    t.add("sub-direct", "Sub Direct", "", boolean, 0, 1, 1, false, {}, "Sub and Noise",
          "Routes the sub oscillator directly around the drive and filter stages", {}, false);
    t.add("noise-level", "Noise Level", "%", continuous, 0, 100, 0.1, 0.0, {}, "Sub and Noise",
          "Output level of the mono noise generator with quadratic amplitude response");
    t.add("noise-color", "Noise Color", "%", continuous, 0, 100, 0.1, 0.0, {}, "Sub and Noise",
          "One-pole low-pass tone of the noise generator from white (0) to dark (100)");

    // Filter (6 parameters)
    const auto when_filter = t.cond({{"filter-type", val_filter_active}});
    t.add("filter-type", "Filter Type", "", choice, 0, 5, 1, std::int32_t{1}, filter_type_choices, "Filter",
          "Per-voice multimode filter response, or Off to bypass filtering", {}, false);
    t.add("filter-cutoff", "Filter Cutoff", "Hz", continuous, 20.0, 20000.0, 0.1, 20000.0, {}, "Filter",
          "Filter cutoff frequency in hertz, internally capped at 45 percent of the sample rate", when_filter, true, ParameterScale::logarithmic);
    t.add("filter-resonance", "Filter Resonance", "%", continuous, 0, 100, 0.1, 10.0, {}, "Filter",
          "Filter resonance mapping logarithmically to Q from 0.5 to 20 without self-oscillation", when_filter);
    t.add("filter-drive", "Filter Drive", "dB", continuous, 0, 24, 0.1, 0.0, {}, "Filter",
          "Pre-filter saturating drive in decibels; 0 dB bypasses the shaper");
    t.add("filter-key", "Filter Key Track", "%", continuous, 0, 100, 0.1, 0.0, {}, "Filter",
          "Keyboard tracking of the filter cutoff centered around middle C (C4)", when_filter);
    t.add("filter-envelope", "Filter Envelope", "st", continuous, -96, 96, 0.1, 0.0, {}, "Filter",
          "Bipolar filter cutoff modulation depth from envelope 2 in semitones", when_filter);

    // Amp, Env 2, Env 3 (13 parameters)
    append_envelope(t, "amp", "Amp", "Amp");
    t.add("amp-velocity", "Amp Velocity", "%", continuous, 0, 100, 0.1, 60.0, {}, "Amp",
          "How strongly MIDI note velocity scales voice amplitude");
    append_envelope(t, "env2", "Env 2", "Env 2");
    append_envelope(t, "env3", "Env 3", "Env 3");

    // LFO 1-2 (14 parameters)
    for (int i = 1; i <= 2; ++i) append_lfo(t, i);

    // Matrix (24 parameters)
    for (int i = 1; i <= 8; ++i) append_mod_slot(t, i);

    // Voice (6 parameters)
    const auto when_poly = t.cond({{"play-mode", val_0}});
    const auto when_glide = t.cond({{"play-mode", val_mono_legato}});
    t.add("play-mode", "Play Mode", "", choice, 0, 2, 1, std::int32_t{0}, play_mode_choices, "Voice",
          "Voice allocation mode: polyphonic, monophonic or legato", {}, false);
    t.add("voices", "Voices", "", integer, 1, 32, 1, std::int32_t{16}, {}, "Voice",
          "Maximum simultaneous voices in polyphonic mode", when_poly, false);
    t.add("glide", "Glide", "ms", continuous, 0, 2000, 0.1, 0.0, {}, "Voice",
          "Pitch portamento time in milliseconds; Mono glides always, Legato on overlap only", when_glide, true, ParameterScale::quadratic);
    t.add("tune", "Master Tune", "ct", continuous, -100, 100, 0.1, 0.0, {}, "Voice",
          "Global fine tuning offset of the synthesizer in cents");
    t.add("level", "Output Level", "dB", continuous, -60, 12, 0.1, -12.0, {}, "Voice",
          "Master output gain in decibels; -60 dB is exact silence");
    t.add("bend-range", "Pitch Bend Range", "st", integer, 0, 48, 1, std::int32_t{2}, {}, "Voice",
          "Semitones that a full pitch bend moves sounding notes up or down", {}, false, ParameterScale::linear);

    return t;
}

const ParameterTable& table() {
    static const ParameterTable instance = build_table();
    return instance;
}

struct SortedIndex {
    std::string_view id;
    std::size_t index;
};

const std::array<SortedIndex, parameter_count>& sorted_indices() {
    static const auto indices = [] {
        std::array<SortedIndex, parameter_count> out{};
        const auto desc = parameter_descriptors();
        for (std::size_t i = 0; i < parameter_count; ++i) out[i] = {desc[i].id, i};
        std::ranges::sort(out, {}, &SortedIndex::id);
        return out;
    }();
    return indices;
}

bool apply_osc_field(OscPatch& osc, std::size_t field, const ParameterValue& value) noexcept {
    switch (field) {
    case 0: osc.on = std::get<bool>(value); return true;
    case 1: osc.wave = static_cast<WaveShape>(std::get<std::int32_t>(value)); return true;
    case 2: osc.width = static_cast<float>(std::get<double>(value) / 100.0); return true;
    case 3: osc.position = static_cast<float>(std::get<double>(value) / 100.0); return true;
    case 4: osc.coarse = std::get<std::int32_t>(value); return true;
    case 5: osc.fine = static_cast<float>(std::get<double>(value)); return true;
    case 6: osc.level = percent_to_amplitude(std::get<double>(value)); return true;
    case 7: osc.pan = static_cast<float>(std::get<double>(value) / 100.0); return true;
    case 8: osc.unison = std::get<std::int32_t>(value); return true;
    case 9: osc.detune = static_cast<float>(std::get<double>(value)); return true;
    case 10: osc.spread = static_cast<float>(std::get<double>(value) / 100.0); return true;
    case 11: osc.phase = static_cast<float>(std::get<double>(value) / 360.0); return true;
    case 12: osc.free_phase = std::get<bool>(value); return true;
    default: return false;
    }
}

bool apply_env_field(EnvPatch& env, std::size_t field, const ParameterValue& value) noexcept {
    switch (field) {
    case 0: env.attack_ms = static_cast<float>(std::get<double>(value)); return true;
    case 1: env.decay_ms = static_cast<float>(std::get<double>(value)); return true;
    case 2: env.sustain = static_cast<float>(std::get<double>(value) / 100.0); return true;
    case 3: env.release_ms = static_cast<float>(std::get<double>(value)); return true;
    default: return false;
    }
}

bool apply_lfo_field(LfoPatch& lfo, std::size_t field, const ParameterValue& value) noexcept {
    switch (field) {
    case 0: lfo.wave = static_cast<LfoWave>(std::get<std::int32_t>(value)); return true;
    case 1: lfo.sync = std::get<bool>(value); return true;
    case 2: lfo.rate_hz = static_cast<float>(std::get<double>(value)); return true;
    case 3: lfo.division = static_cast<LfoDivision>(std::get<std::int32_t>(value)); return true;
    case 4: lfo.scope = static_cast<LfoScope>(std::get<std::int32_t>(value)); return true;
    case 5: lfo.phase = static_cast<float>(std::get<double>(value) / 360.0); return true;
    case 6: lfo.fade_ms = static_cast<float>(std::get<double>(value)); return true;
    default: return false;
    }
}

bool apply_mod_field(ModSlotPatch& slot, std::size_t field, const ParameterValue& value) noexcept {
    switch (field) {
    case 0: slot.source = static_cast<ModSource>(std::get<std::int32_t>(value)); return true;
    case 1: slot.target = static_cast<ModTarget>(std::get<std::int32_t>(value)); return true;
    case 2: slot.amount = static_cast<float>(std::get<double>(value) / 100.0); return true;
    default: return false;
    }
}

} // namespace

std::span<const ParameterDescriptor> parameter_descriptors() noexcept {
    return table().descriptors;
}

std::size_t find_parameter_index(std::string_view id) noexcept {
    const auto& list = sorted_indices();
    const auto it = std::ranges::lower_bound(list, id, {}, &SortedIndex::id);
    if (it == list.end() || it->id != id) return parameter_count;
    return it->index;
}

bool apply_parameter(Patch& patch, std::size_t index, const ParameterValue& value) noexcept {
    if (index < 39) return apply_osc_field(patch.osc[index / 13], index % 13, value);
    if (index == 39) { patch.pm_3_2 = percent_to_pm_cycles(std::get<double>(value)); return true; }
    if (index == 40) { patch.pm_3_1 = percent_to_pm_cycles(std::get<double>(value)); return true; }
    if (index == 41) { patch.pm_2_1 = percent_to_pm_cycles(std::get<double>(value)); return true; }
    if (index == 42) { patch.sub.level = percent_to_amplitude(std::get<double>(value)); return true; }
    if (index == 43) { patch.sub.wave = static_cast<SubWave>(std::get<std::int32_t>(value)); return true; }
    if (index == 44) { patch.sub.octave = std::get<std::int32_t>(value); return true; }
    if (index == 45) { patch.sub.direct = std::get<bool>(value); return true; }
    if (index == 46) { patch.noise.level = percent_to_amplitude(std::get<double>(value)); return true; }
    if (index == 47) { patch.noise.color = static_cast<float>(std::get<double>(value) / 100.0); return true; }
    if (index == 48) { patch.filter.type = static_cast<FilterType>(std::get<std::int32_t>(value)); return true; }
    if (index == 49) { patch.filter.cutoff_hz = static_cast<float>(std::get<double>(value)); return true; }
    if (index == 50) { patch.filter.resonance = static_cast<float>(std::get<double>(value) / 100.0); return true; }
    if (index == 51) { patch.filter.drive_db = static_cast<float>(std::get<double>(value)); return true; }
    if (index == 52) { patch.filter.key_track = static_cast<float>(std::get<double>(value) / 100.0); return true; }
    if (index == 53) { patch.filter.env_st = static_cast<float>(std::get<double>(value)); return true; }
    if (index >= 54 && index < 58) return apply_env_field(patch.amp, index - 54, value);
    if (index == 58) { patch.amp_velocity = static_cast<float>(std::get<double>(value) / 100.0); return true; }
    if (index >= 59 && index < 63) return apply_env_field(patch.env2, index - 59, value);
    if (index >= 63 && index < 67) return apply_env_field(patch.env3, index - 63, value);
    if (index >= 67 && index < 81) return apply_lfo_field(patch.lfo[(index - 67) / 7], (index - 67) % 7, value);
    if (index >= 81 && index < 105) return apply_mod_field(patch.mod[(index - 81) / 3], (index - 81) % 3, value);
    if (index == 105) { patch.play_mode = static_cast<PlayMode>(std::get<std::int32_t>(value)); return true; }
    if (index == 106) { patch.voices = std::get<std::int32_t>(value); return true; }
    if (index == 107) { patch.glide_ms = static_cast<float>(std::get<double>(value)); return true; }
    if (index == 108) { patch.tune_ct = static_cast<float>(std::get<double>(value)); return true; }
    if (index == 109) {
        patch.level_db = static_cast<float>(std::get<double>(value));
        patch.output_gain = level_db_to_gain(patch.level_db);
        return true;
    }
    if (index == 110) {
        patch.bend_range = std::get<std::int32_t>(value);
        return true;
    }
    return false;
}

Patch patch_from_state(const DeviceState& state) {
    Patch patch{};
    const auto desc = parameter_descriptors();
    for (std::size_t i = 0; i < desc.size(); ++i) {
        const auto* v = device_value(state, desc[i].id);
        apply_parameter(patch, i, v ? *v : desc[i].initial);
    }
    return patch;
}

void validate_state(const DeviceState& state) {
    validate_user_waves(state.opaque);
}

} // namespace kj::native::wave_synth_detail
