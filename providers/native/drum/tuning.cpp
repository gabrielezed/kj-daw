#include "tuning.hpp"

#include <algorithm>
#include <cmath>

namespace kj::native::drumming {
namespace {

constexpr double settled = .5;       // Semitones from the final pitch at which the sweep counts as arrived.
constexpr double faded = -20;        // Decibels. A tone that settles later is a sweep without a pitch.
constexpr double buried = .25;       // A tone below this share of the loudest other source does not carry the pitch.
constexpr double fewest_cycles = 4;  // While the settled tone falls by 40 dB.
constexpr int fifth_above = 7;          // Semitones

bool clear_tone(const Values& v) noexcept {
    const auto gain = [&](Id id) { return v[id] * v[id]; };
    if (v[tone_level] <= 0 || gain(tone_level) < buried * std::max({gain(noise_level), gain(metal_level), gain(sample_level)})) return false;
    const auto sweep = std::abs(v[tone_sweep]);
    const auto arrival = sweep > settled ? v[tone_sweep_time] / 3 * std::log10(sweep / settled) : 0.;
    if (-60 * arrival / v[tone_decay] < faded) return false;
    return v[tone_pitch] * v[tone_decay] / 1'000 * 40 / 60 >= fewest_cycles;
}

constexpr ParameterChoice key_choices[]{{0, "C"}, {1, "C#"}, {2, "D"}, {3, "D#"}, {4, "E"}, {5, "F"},
                                        {6, "F#"}, {7, "G"}, {8, "G#"}, {9, "A"}, {10, "A#"}, {11, "B"}};
constexpr ParameterChoice degree_choices[]{{0, "Root"}, {1, "Fifth"}};
constexpr ParameterDescriptor arguments[]{
    {"key", "Key", "", ParameterKind::choice, 0, 11, 1, std::int32_t{0}, key_choices, {}, {}, "Root of the key of the song, major or minor"}};
constexpr ParameterDescriptor results[]{
    {"note", "Note", "note", ParameterKind::integer, 0, 127, 1, std::int32_t{60}},
    {"degree", "Degree", "", ParameterKind::choice, 0, 1, 1, std::int32_t{0}, degree_choices},
    {"frequency", "Frequency", "Hz", ParameterKind::continuous, parameters[tone_pitch].minimum, parameters[tone_pitch].maximum, .01, 50.},
    {"cents", "Change", "ct", ParameterKind::continuous, -1'200, 1'200, .1, 0.}};

Tuning required(const DeviceOperationContext& context) {
    const auto tuning = tuning_for(values_of(context.state), std::get<std::int32_t>(context.arguments.front().value));
    if (!tuning) throw Error(ErrorCode::invalid, "This drum has no clear tone to tune: its tone is off, too short, too quiet or still sweeping");
    return *tuning;
}

} // namespace

std::optional<Tuning> tuning_for(const Values& values, int key) noexcept {
    if (!clear_tone(values)) return std::nullopt;
    const auto& range = parameters[tone_pitch];
    const auto present = values[tone_pitch];
    std::optional<Tuning> best;
    for (const bool fifth : {false, true})
        for (int note = (key + (fifth ? fifth_above : 0)) % 12; note < 128; note += 12) {
            const auto frequency = 440 * std::exp2((note - 69) / 12.);
            if (frequency < range.minimum || frequency > range.maximum) continue;
            const auto cents = 1'200 * std::log2(frequency / present);
            // The root wins when both are equally near.
            if (!best || std::abs(cents) < std::abs(best->cents) - 1e-6) best = Tuning{note, fifth, frequency, cents};
        }
    return best;
}

std::span<const ParameterDescriptor> key_arguments() noexcept { return arguments; }
std::span<const ParameterDescriptor> tuning_results() noexcept { return results; }

DeviceState tune_to_key(const DeviceOperationContext& context) {
    const auto tuning = required(context);
    auto next = context.state;
    for (auto& entry : next.parameters)
        if (entry.id == parameters[tone_pitch].id) entry.value = tuning.frequency;
    return next;
}
std::vector<DeviceParameter> key_tuning(const DeviceOperationContext& context) {
    const auto tuning = required(context);
    return {{"note", static_cast<std::int32_t>(tuning.note)}, {"degree", std::int32_t{tuning.fifth}}, {"frequency", tuning.frequency}, {"cents", tuning.cents}};
}

} // namespace kj::native::drumming
