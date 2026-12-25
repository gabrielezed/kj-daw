#pragma once

#include "../mix/scales.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

// INST-004 (#210): the controls of kj.drum. The engine, the factory sounds and the panel share them.
namespace kj::native::drumming {

enum Id : std::size_t {
    play, release, overlap, follow_keyboard, root, velocity, velocity_tone, vary, level,
    tone_level, tone_pitch, tone_sweep, tone_sweep_time, tone_decay, tone_second, tone_ratio, tone_click,
    noise_level, noise_filter, noise_cutoff, noise_resonance, noise_decay, noise_bursts, noise_spacing,
    metal_level, metal_pitch, metal_decay, metal_cutoff,
    sample_level, sample_start, sample_end, sample_pitch, sample_decay, sample_reverse,
    drive, low_cut, high_cut, count
};

inline constexpr double lowest_cut = 20, highest_cut = 20'000, whole_sample = 30'000, silent_level = -60;
inline constexpr std::string_view sample_binding = "sample";

inline constexpr ParameterChoice play_choices[]{{0, "One Shot"}, {1, "Gate"}};
inline constexpr ParameterChoice filter_choices[]{{0, "Low"}, {1, "Band"}, {2, "High"}};
inline constexpr std::int32_t gate_only[]{1}, on_only[]{1}, several[]{2, 3, 4, 5, 6, 7, 8};
inline constexpr ParameterCondition gated[]{{"play", gate_only}}, following[]{{"follow-keyboard", on_only}},
    clapping[]{{"noise-bursts", several}};
inline constexpr ParameterConstraint before_end[]{{ParameterRelation::less, "sample-end"}},
    after_start[]{{ParameterRelation::greater, "sample-start"}};

constexpr ParameterDescriptor discrete(std::string_view id, std::string_view label, ParameterKind kind, double minimum, double maximum,
                                       ParameterValue initial, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", kind, minimum, maximum, 1, initial};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}

inline constexpr auto parameters = [] {
    constexpr auto logarithmic = ParameterScale::logarithmic, quadratic = ParameterScale::quadratic;
    std::array<ParameterDescriptor, count> list{};
    list[play] = discrete("play", "Play", ParameterKind::choice, 0, 1, std::int32_t{0},
        "One Shot plays the whole hit whatever the note length. Gate releases it when the note ends: short notes for a closed hat, long ones for an open hat.");
    list[play].choices = play_choices;
    list[release] = quantity("release", "Release", "ms", 1, 2'000, .1, 40., "How long the hit takes to fade after the note ends, down to -60 dB.", quadratic);
    list[release].active_when = gated;
    list[overlap] = discrete("overlap", "Overlap", ParameterKind::boolean, 0, 1, false,
        "Off: a new hit cuts the one before. On: up to eight hits ring together.");
    list[follow_keyboard] = discrete("follow-keyboard", "Keys", ParameterKind::boolean, 0, 1, false,
        "On: tone, metal and sample follow the key and the pitch bend, for tuned basses and toms. Off: every key plays the same sound.");
    list[root] = discrete("root", "Root", ParameterKind::integer, 0, 127, std::int32_t{60}, "The key that plays the pitch set by the controls.");
    list[root].unit = "note";
    list[root].active_when = following;
    list[velocity] = quantity("velocity", "Velocity", "%", 0, 100, .1, 100., "How much softer notes are quieter.");
    list[velocity_tone] = quantity("velocity-tone", "Velocity Tone", "%", 0, 100, .1, 0., "How much softer notes are darker and sweep less.");
    list[vary] = quantity("vary", "Vary", "%", 0, 100, .1, 0.,
        "Small differences in level, pitch, decay and brightness between hits. The timing never moves, and every render is the same.");
    list[level] = quantity("level", "Level", "dB", silent_level, 12, .01, -6., "Level of the whole drum. -60 dB is silence.");

    list[tone_level] = quantity("tone-level", "Tone Level", "%", 0, 100, .1, 100., "Level of the pitched body of the drum.", quadratic);
    list[tone_pitch] = quantity("tone-pitch", "Tone Pitch", "Hz", 20, 8'000, .01, 50., "Where the pitch of the tone ends after the sweep.", logarithmic);
    list[tone_sweep] = quantity("tone-sweep", "Tone Sweep", "st", -48, 72, .01, 24., "How far above or below its final pitch the tone starts. The punch of a kick.");
    list[tone_sweep_time] = quantity("tone-sweep-time", "Tone Sweep Time", "ms", 1, 1'000, .01, 45., "How long the pitch takes to arrive.", quadratic);
    list[tone_decay] = quantity("tone-decay", "Tone Decay", "ms", 5, 8'000, .1, 450., "How long the tone takes to fall by 60 dB.", quadratic);
    list[tone_second] = quantity("tone-second", "Tone Second", "%", 0, 100, .1, 0., "Level of a second, shorter partial, for snares, toms and cowbells.", quadratic);
    list[tone_ratio] = quantity("tone-ratio", "Tone Ratio", "", 1, 4, .001, 1.83, "Pitch of the second partial as a multiple of the first.");
    list[tone_click] = quantity("tone-click", "Tone Click", "%", 0, 100, .1, 15., "A pulse of one millisecond at the start.", quadratic);

    list[noise_level] = quantity("noise-level", "Noise Level", "%", 0, 100, .1, 0., "Level of the noise: the wires of a snare, a clap, the air of a hat.", quadratic);
    list[noise_filter] = discrete("noise-filter", "Noise Filter", ParameterKind::choice, 0, 2, std::int32_t{2}, "Which part of the noise stays. A change is heard from the next hit.");
    list[noise_filter].choices = filter_choices;
    list[noise_cutoff] = quantity("noise-cutoff", "Noise Cutoff", "Hz", 100, 18'000, .1, 2'000., "Frequency of the noise filter.", logarithmic);
    list[noise_resonance] = quantity("noise-resonance", "Noise Resonance", "", .5, 10, .001, .7, "How strongly the noise filter rings, as a Q factor.", logarithmic);
    list[noise_decay] = quantity("noise-decay", "Noise Decay", "ms", 5, 8'000, .1, 180., "How long the noise takes to fall by 60 dB.", quadratic);
    list[noise_bursts] = discrete("noise-bursts", "Noise Bursts", ParameterKind::integer, 1, 8, std::int32_t{1}, "Quick repeats before the decay. Three or four make a clap.");
    list[noise_spacing] = quantity("noise-spacing", "Noise Spacing", "ms", 3, 40, .01, 11., "Time between the bursts. A change is heard from the next hit.");
    list[noise_spacing].active_when = clapping;

    list[metal_level] = quantity("metal-level", "Metal Level", "%", 0, 100, .1, 0., "Level of six uneven square waves: hats, cymbals and industrial hits.", quadratic);
    list[metal_pitch] = quantity("metal-pitch", "Metal Pitch", "st", -24, 36, .01, 0., "Moves all six waves together.");
    list[metal_decay] = quantity("metal-decay", "Metal Decay", "ms", 5, 8'000, .1, 80., "How long the metal takes to fall by 60 dB.", quadratic);
    list[metal_cutoff] = quantity("metal-cutoff", "Metal Cutoff", "Hz", 500, 16'000, .1, 7'000., "Removes the metal below this frequency. Higher is thinner.", logarithmic);

    list[sample_level] = quantity("sample-level", "Sample Level", "%", 0, 100, .1, 0., "Level of the assigned sample.", quadratic);
    list[sample_start] = quantity("sample-start", "Sample Start", "%", 0, 100, .001, 0., "First part of the sample to play. A change is heard from the next hit.");
    list[sample_start].binding = sample_binding;
    list[sample_start].constraints = before_end;
    list[sample_end] = quantity("sample-end", "Sample End", "%", 0, 100, .001, 100., "Where the sample stops. A change is heard from the next hit.");
    list[sample_end].binding = sample_binding;
    list[sample_end].constraints = after_start;
    list[sample_pitch] = quantity("sample-pitch", "Sample Pitch", "st", -48, 48, .01, 0., "Transposes the sample by changing its speed.");
    list[sample_decay] = quantity("sample-decay", "Sample Decay", "ms", 5, whole_sample, .1, whole_sample,
        "How long the sample takes to fall by 60 dB. At the top it plays to its end without fading.", quadratic);
    list[sample_reverse] = discrete("sample-reverse", "Sample Reverse", ParameterKind::boolean, 0, 1, false, "Plays the sample backwards, from the next hit.");

    list[drive] = quantity("drive", "Drive", "dB", 0, 36, .01, 0., "Pushes the whole hit into a soft curve: thicker, then distorted. 0 is clean.");
    list[low_cut] = quantity("low-cut", "Low Cut", "Hz", lowest_cut, 2'000, .01, lowest_cut, "Removes the sound below this frequency. Off at 20 Hz.", logarithmic);
    list[high_cut] = quantity("high-cut", "High Cut", "Hz", 200, highest_cut, .1, highest_cut, "Removes the sound above this frequency. Off at 20 kHz.", logarithmic);

    for (std::size_t i = 0; i < count; ++i)
        list[i].group = i <= level ? "Hit" : i <= tone_click ? "Tone" : i <= noise_spacing ? "Noise" : i <= metal_cutoff ? "Metal"
                      : i <= sample_reverse ? "Sample" : "Shape";
    return list;
}();

inline std::size_t find_parameter(std::string_view id) noexcept {
    for (std::size_t i = 0; i < count; ++i)
        if (parameters[i].id == id) return i;
    return count;
}
inline double number(const ParameterValue& value) noexcept {
    if (const auto* flag = std::get_if<bool>(&value)) return *flag ? 1 : 0;
    if (const auto* whole = std::get_if<std::int32_t>(&value)) return *whole;
    return *std::get_if<double>(&value);
}
inline ParameterValue value_of(std::size_t index, double number) {
    switch (parameters[index].kind) {
    case ParameterKind::boolean: return number >= .5;
    case ParameterKind::continuous: return number;
    default: return static_cast<std::int32_t>(std::lround(number));
    }
}

// Every parameter as a number, in the order of Id.
using Values = std::array<double, count>;
inline Values values_of(const DeviceState& state) {
    Values values{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto* stored = device_value(state, parameters[i].id);
        values[i] = number(stored ? *stored : parameters[i].initial);
    }
    return values;
}

} // namespace kj::native::drumming
