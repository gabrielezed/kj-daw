#include <kj/native/multiband.hpp>

#include "../mix/scales.hpp"
#include "parameters.hpp"

#include <optional>
#include <string>
#include <vector>

namespace kj::native::multiband_detail {
namespace {

constexpr ParameterChoice keys[]{{0, "Own Input"}, {1, "External"}};
constexpr ParameterChoice targets[]{{0, "Stereo"}, {1, "Mid"}, {2, "Side"}};
constexpr ParameterChoice slopes[]{{0, "12 dB/oct"}, {1, "24 dB/oct"}, {2, "48 dB/oct"}};
constexpr ParameterChoice lookaheads[]{{0, "Off"}, {1, "1 ms"}, {2, "2 ms"}, {3, "5 ms"}, {4, "10 ms"}, {5, "20 ms"}};
static_assert(std::size(lookaheads) == std::size(lookahead_ms));
constexpr ParameterChoice solos[]{{0, "Off"}, {1, "Band 1"}, {2, "Band 2"}, {3, "Band 3"}, {4, "Band 4"}, {5, "Band 5"}, {6, "Band 6"}};
static_assert(std::size(solos) == bands + 1);
constexpr auto logarithmic = ParameterScale::logarithmic;

// A band that is switched on without other settings finds free space.
constexpr std::array<std::pair<double, double>, bands> places{{
    {120, 2'000}, {2'000, 6'000}, {6'000, 12'000}, {12'000, highest_edge}, {40, 120}, {lowest_edge, 40}}};

constexpr ParameterDescriptor choice(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                                     std::int32_t initial, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, static_cast<double>(choices.front().value),
                                   static_cast<double>(choices.back().value), 1, initial, choices};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}
constexpr ParameterDescriptor toggle(std::string_view id, std::string_view label, bool initial, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::boolean, 0, 1, 1, initial};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}

// The descriptors of one band without its number.
constexpr std::array<ParameterDescriptor, fields> band_fields{
    toggle("on", "On", false, "Switches the band on. The parts of the spectrum without a band pass unchanged."),
    quantity("low", "Low Edge", "Hz", lowest_edge, highest_edge, .01, 120, "Lower edge of the band. At 10 Hz the band has no lower edge.", logarithmic),
    quantity("high", "High Edge", "Hz", lowest_edge, highest_edge, .01, 2'000, "Upper edge of the band. At 30 kHz the band has no upper edge.", logarithmic),
    quantity("above-threshold", "Above Threshold", "dBFS", -80, 0, .01, -24, "The band changes when its level rises above this."),
    quantity("above-range", "Above Range", "dB", -30, 30, .01, -12,
             "Largest change above the upper threshold. Negative compresses, positive expands upwards, 0 is off."),
    quantity("above-ratio", "Above Ratio", ":1", 1, 100, .01, 3, "How strongly the level above the upper threshold changes. 100 means infinite.", logarithmic),
    quantity("below-threshold", "Below Threshold", "dBFS", -80, 0, .01, -50, "The band changes when its level falls below this."),
    quantity("below-range", "Below Range", "dB", -30, 30, .01, 0,
             "Largest change below the lower threshold. Positive raises quiet sound, negative lowers it, 0 is off."),
    quantity("below-ratio", "Below Ratio", ":1", 1, 100, .01, 2, "How strongly the level below the lower threshold changes. 100 means infinite.", logarithmic),
    quantity("attack", "Attack", "ms", .1, 500, .01, 10, "How fast the band reacts to a rising level.", logarithmic),
    quantity("release", "Release", "ms", 1, 5'000, .01, 120,
             "How fast the band reacts to a falling level. Never shorter than two waves of the lowest tone in the band.", logarithmic),
    choice("key", "Key", keys, 0, "What the band listens to: the input, or the sidechain of the insert. Both are filtered by the edges of the band."),
    choice("target", "Target", targets, 0, "Which part of the stereo image the band changes."),
    quantity("output", "Band Output", "dB", -30, 30, .01, 0, "Steady gain of the band, added to its changes.")};

struct Table {
    std::vector<std::string> texts;
    std::array<std::array<ParameterConstraint, 1>, bands * 4> constraints;
    std::array<std::array<ParameterCondition, 1>, bands> while_on;
    std::array<ParameterDescriptor, count> parameters{};
    std::array<ReadingDescriptor, read_count> readings{};

    Table() {
        texts.reserve(count * 4 + read_count * 3); // The views below point into it.
        const auto keep = [&](std::string text) -> std::string_view { return texts.emplace_back(std::move(text)); };
        static constexpr std::int32_t yes[]{1};
        for (std::size_t b = 0; b < bands; ++b) {
            const auto digit = std::to_string(b + 1), prefix = "b" + digit + "-", name = "Band " + digit;
            const auto group = keep(name);
            for (std::size_t f = 0; f < fields; ++f) {
                auto& parameter = parameters[b * fields + f];
                parameter = band_fields[f];
                parameter.id = keep(prefix + std::string(band_fields[f].id));
                parameter.label = keep((f == band_output ? "Band " + digit + " " : name + " ") +
                                       std::string(f == band_output ? "Output" : band_fields[f].label));
                parameter.group = group;
            }
            const auto id = [&](Field field) { return parameters[at(b, field)].id; };
            parameters[at(b, on)].initial = b == 0;
            parameters[at(b, low)].initial = places[b].first;
            parameters[at(b, high)].initial = places[b].second;
            while_on[b] = {{{id(on), yes}}};
            for (std::size_t f = 1; f < fields; ++f) parameters[b * fields + f].active_when = while_on[b];
            const auto rule = [&](std::size_t slot, Field field, ParameterRelation relation, Field other) {
                constraints[b * 4 + slot] = {{{relation, id(other)}}};
                parameters[at(b, field)].constraints = constraints[b * 4 + slot];
            };
            rule(0, low, ParameterRelation::less, high);
            rule(1, high, ParameterRelation::greater, low);
            rule(2, below_threshold, ParameterRelation::less_or_equal, above_threshold);
            rule(3, above_threshold, ParameterRelation::greater_or_equal, below_threshold);

            auto* reading = &readings[b * per_band];
            reading[read_level] = {keep(prefix + "level"), keep(name + " Level"), "dBFS", -100, 20, "Level in the band that is compared with the thresholds."};
            reading[read_cut] = {keep(prefix + "cut"), keep(name + " Cut"), "dB", 0, largest_change, "How much the dynamics lower the band."};
            reading[read_boost] = {keep(prefix + "boost"), keep(name + " Boost"), "dB", 0, largest_change, "How much the dynamics raise the band."};
        }
        parameters[slope] = choice("slope", "Slope", slopes, 1, "Steepness of every edge. A steeper edge separates more and changes the phase more while it works.");
        parameters[slope].restarts = true;
        parameters[knee] = quantity("knee", "Knee", "dB", 0, 72, .01, 12, "Width of the soft transition around every threshold.");
        parameters[channel_link] = quantity("link", "Link", "%", 0, 100, .1, 100, "At 100 % both channels get the change of the louder one. Acts on bands with the Stereo target.");
        parameters[lookahead] = choice("lookahead", "Look-ahead", lookaheads, 0,
                                       "Reacts this much before the sound. Delays the track by the same time, which KJ compensates.");
        parameters[lookahead].restarts = true;
        parameters[wet] = quantity("mix", "Mix", "%", 0, 200, .1, 100, "Scales every gain change, in decibels. 0 % leaves the sound unchanged, 200 % doubles the effect.");
        parameters[output] = quantity("output", "Output", "dB", -36, 36, .01, 0, "Gain after all bands.");
        for (std::size_t i = slope; i < count; ++i) parameters[i].group = "All Bands";
        readings[read_input] = {"input", "Input", "dBFS", -100, 20, "Peak of the louder input channel."};
        readings[read_output] = {"output", "Output", "dBFS", -100, 20, "Peak of the louder output channel."};
    }
};
const Table& table() {
    static const Table made;
    return made;
}

constexpr std::array<ParameterDescriptor, listen_count> listening_controls{
    toggle("difference", "Difference", false, "Hear only what the bands change."),
    choice("solo", "Solo Band", solos, 0, "Hear only the region of one band, after the effect."),
    choice("key", "Hear the Key", solos, 0, "Hear what the detector of one band hears."),
    toggle("equal-loudness", "Equal Loudness", false, "Plays the result as loud as the input, for a fair comparison.")};

constexpr SignalDescriptor heard[]{{"input", "Input", "The sound before the bands, at the time of the output."},
                                  {"output", "Output", "The sound after the bands and the output gain, without listening controls."}};

// --- Operations -------------------------------------------------------------------------------------------------------

using Values = std::array<double, count>;
constexpr double same_edge = 1e-6; // Relative. Values that a text or a knob wrote twice are equal.
bool meets(double a, double b) { return std::abs(a - b) <= same_edge * std::max(a, b); }

std::string name_of(std::size_t band) { return "Band " + std::to_string(band + 1); }

void write(DeviceState& state, std::size_t index, double value) {
    const auto& parameter = table().parameters[index];
    const auto found = std::ranges::find(state.parameters, parameter.id, &DeviceParameter::id);
    ParameterValue typed = value;
    if (parameter.kind == ParameterKind::boolean) typed = value != 0;
    else if (parameter.kind == ParameterKind::choice) typed = static_cast<std::int32_t>(value);
    if (found != state.parameters.end()) found->value = typed;
    else {
        const auto place = std::ranges::lower_bound(state.parameters, parameter.id, {}, &DeviceParameter::id);
        state.parameters.insert(place, {std::string(parameter.id), typed});
    }
}
double argument(const DeviceOperationContext& context, std::size_t index) { return number(context.arguments[index].value); }
// The index of a band that the caller names from 1, and that is on.
std::size_t used_band(const DeviceOperationContext& context, const Values& values) {
    const auto band = static_cast<std::size_t>(argument(context, 0)) - 1;
    if (values[at(band, on)] == 0) throw Error(ErrorCode::invalid, name_of(band) + " is off");
    return band;
}
std::size_t free_band(const Values& values) {
    for (std::size_t b = 0; b < bands; ++b)
        if (values[at(b, on)] == 0) return b;
    throw Error(ErrorCode::limit, "All six bands are in use");
}

DeviceState add_band(const DeviceOperationContext& context) {
    const auto values = numbers(context.state);
    const auto from = argument(context, 0), to = argument(context, 1);
    const auto band = free_band(values);
    auto state = context.state;
    for (std::size_t f = 0; f < fields; ++f) write(state, band * fields + f, number(band_fields[f].initial));
    write(state, at(band, on), 1);
    write(state, at(band, low), from);
    write(state, at(band, high), to);
    validate(state); // Explains what stands in the way.
    return state;
}
DeviceState remove_band(const DeviceOperationContext& context) {
    const auto band = used_band(context, numbers(context.state));
    auto state = context.state;
    write(state, at(band, on), 0);
    return state;
}
DeviceState split_band(const DeviceOperationContext& context) {
    const auto values = numbers(context.state);
    const auto band = used_band(context, values), other = free_band(values);
    const auto place = argument(context, 1);
    if (place <= values[at(band, low)] || place >= values[at(band, high)])
        throw Error(ErrorCode::invalid, "The frequency lies outside " + name_of(band));
    auto state = context.state;
    for (std::size_t f = 0; f < fields; ++f) write(state, other * fields + f, values[band * fields + f]);
    write(state, at(band, high), place);
    write(state, at(other, low), place);
    return state;
}
DeviceState move_crossover(const DeviceOperationContext& context) {
    const auto values = numbers(context.state);
    const auto band = used_band(context, values);
    const auto field = argument(context, 1) == 0 ? low : high, facing = field == low ? high : low;
    const auto before = values[at(band, field)];
    auto state = context.state;
    write(state, at(band, field), argument(context, 2));
    for (std::size_t b = 0; b < bands; ++b)
        if (b != band && values[at(b, on)] != 0 && meets(values[at(b, facing)], before)) write(state, at(b, facing), argument(context, 2));
    validate(state);
    return state;
}

enum class Setting { thresholds, above_threshold, above_range, below_threshold, below_range, attack, release, output };
constexpr ParameterChoice settings[]{{0, "Both Thresholds"}, {1, "Above Threshold"}, {2, "Above Range"}, {3, "Below Threshold"},
                                     {4, "Below Range"}, {5, "Attack"}, {6, "Release"}, {7, "Band Output"}};
DeviceState adjust_all(const DeviceOperationContext& context) {
    const auto values = numbers(context.state);
    const auto setting = static_cast<Setting>(static_cast<int>(argument(context, 0)));
    const auto amount = argument(context, 1), tilt = argument(context, 2);
    std::vector<std::size_t> used;
    for (std::size_t b = 0; b < bands; ++b) if (values[at(b, on)] != 0) used.push_back(b);
    if (used.empty()) throw Error(ErrorCode::invalid, "No band is on");
    std::ranges::sort(used, {}, [&](std::size_t b) { return values[at(b, low)]; });
    auto state = context.state;
    for (std::size_t i = 0; i < used.size(); ++i) {
        const auto b = used[i];
        // The tilt turns around the middle of the bands: half of it below, half above.
        const auto share = used.size() > 1 ? static_cast<double>(i) / static_cast<double>(used.size() - 1) - .5 : 0.;
        const auto change = amount + tilt * share;
        const auto apply = [&](Field field, bool octaves = false) {
            const auto& parameter = table().parameters[at(b, field)];
            const auto value = values[at(b, field)];
            const auto next = std::clamp(octaves ? value * std::exp2(change) : value + change, parameter.minimum, parameter.maximum);
            write(state, at(b, field), next);
            return next;
        };
        switch (setting) {
        case Setting::thresholds: apply(above_threshold); apply(below_threshold); break;
        // One threshold stops at the other.
        case Setting::above_threshold: write(state, at(b, above_threshold), std::max(apply(above_threshold), values[at(b, below_threshold)])); break;
        case Setting::below_threshold: write(state, at(b, below_threshold), std::min(apply(below_threshold), values[at(b, above_threshold)])); break;
        case Setting::above_range: apply(above_range); break;
        case Setting::below_range: apply(below_range); break;
        case Setting::attack: apply(attack, true); break;
        case Setting::release: apply(release, true); break;
        case Setting::output: apply(band_output); break;
        }
    }
    return state;
}

std::vector<DeviceParameter> band_curve(const DeviceOperationContext& context) {
    const auto values = numbers(context.state);
    const auto band = static_cast<std::size_t>(argument(context, 0)) - 1;
    const auto level = argument(context, 1);
    const auto dynamic = curve_of(values, band).change(level), mixed = values[wet] / 100;
    const auto total = total_change(dynamic, values[at(band, band_output)], mixed);
    const auto from = values[at(band, low)], to = values[at(band, high)];
    return {{"output", level + total + values[output]}, {"change", dynamic * mixed},
            {"reached", band_response(order_of(values[slope]), from, to, total, middle(from, to))}};
}

constexpr ParameterDescriptor band_argument{"band", "Band", "", ParameterKind::integer, 1, bands, 1, std::int32_t{1}};
constexpr std::array band_arguments{band_argument};
constexpr std::array add_arguments{quantity("low", "Low Edge", "Hz", lowest_edge, highest_edge, .01, 2'000, "10 Hz leaves the band open below.", logarithmic),
                                   quantity("high", "High Edge", "Hz", lowest_edge, highest_edge, .01, 6'000, "30 kHz leaves the band open above.", logarithmic)};
constexpr std::array split_arguments{band_argument, quantity("frequency", "Frequency", "Hz", lowest_edge, highest_edge, .01, 500, "Where the two halves meet.", logarithmic)};
constexpr ParameterChoice edge_choices[]{{0, "Low"}, {1, "High"}};
constexpr std::array move_arguments{band_argument, choice("edge", "Edge", edge_choices, 1, "Which edge of the band moves."),
                                    quantity("frequency", "Frequency", "Hz", lowest_edge, highest_edge, .01, 2'000, "The new place of the edge.", logarithmic)};
constexpr std::array adjust_arguments{
    choice("setting", "Setting", settings, 0, "What changes in every band that is on."),
    quantity("amount", "Amount", "", -80, 80, .01, 0, "In dB. For attack and release in doublings: 1 is twice the time, -1 is half."),
    quantity("tilt", "Tilt", "", -80, 80, .01, 0, "Difference between the highest and the lowest band, in the same measure.")};
constexpr std::array curve_arguments{band_argument, quantity("level", "Level", "dBFS", -100, 20, .01, -12, "Peak level of a steady sine inside the band.")};
constexpr std::array curve_results{
    quantity("output", "Output Level", "dBFS", -240, 160, 0, 0, "Level at rest, with band output, mix and output."),
    quantity("change", "Change", "dB", -largest_change * 4, largest_change * 4, 0, 0, "Gain change of the dynamics at rest, after mix."),
    quantity("reached", "Reached", "dB", -largest_change, largest_change, 0, 0,
             "Gain in the middle of the band without Output. A narrow band with a gentle slope stays below what its settings ask.")};
constexpr std::array declared{
    DeviceOperation{"add-band", "Add Band", "Switches on a free band between two frequencies, with default settings",
                    DeviceOperationKind::mutation, add_arguments, {}, "A free band, and no other band between the two edges", false, add_band},
    DeviceOperation{"remove-band", "Remove Band", "Switches a band off. Its region then passes unchanged",
                    DeviceOperationKind::mutation, band_arguments, {}, "The band is on", false, remove_band},
    DeviceOperation{"split-band", "Split Band", "Divides a band in two that meet at a frequency. Both keep the settings of the band",
                    DeviceOperationKind::mutation, split_arguments, {}, "The band is on, the frequency lies inside it, and one band is free", false, split_band},
    DeviceOperation{"move-crossover", "Move Crossover", "Moves an edge of a band. A band that shares the edge follows",
                    DeviceOperationKind::mutation, move_arguments, {}, "The band is on, and the new place passes no other edge", false, move_crossover},
    DeviceOperation{"adjust-all", "Adjust All Bands", "Offsets one setting of every band that is on, with a tilt from the lowest to the highest band. Values stop at their limits",
                    DeviceOperationKind::mutation, adjust_arguments, {}, "At least one band is on", false, adjust_all},
    DeviceOperation{"band-curve", "Band Curve", "Returns what a band does at rest with an input level",
                    DeviceOperationKind::query, curve_arguments, curve_results, {}, false, nullptr, band_curve}};
} // namespace

std::span<const ParameterDescriptor> parameters() { return table().parameters; }
std::span<const ReadingDescriptor> readings() { return table().readings; }
std::span<const SignalDescriptor> signals() { return heard; }
std::span<const ParameterDescriptor> listening() { return listening_controls; }
std::span<const DeviceOperation> operations() { return declared; }

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }
std::array<double, count> numbers(const DeviceState& state) {
    std::array<double, count> values{};
    const auto list = parameters();
    for (std::size_t i = 0; i < count; ++i) {
        const auto* stored = device_value(state, list[i].id);
        values[i] = number(stored ? *stored : list[i].initial);
    }
    return values;
}

void validate(const DeviceState& state) {
    const auto values = numbers(state);
    for (std::size_t b = 0; b < bands; ++b) {
        const auto value = [&](Field field) { return values[at(b, field)]; };
        if (value(low) >= value(high)) throw Error(ErrorCode::invalid, name_of(b) + " needs a low edge below its high edge");
        if (value(below_threshold) > value(above_threshold))
            throw Error(ErrorCode::invalid, name_of(b) + " needs its below threshold at or under its above threshold");
        if (value(on) == 0) continue;
        for (std::size_t other = b + 1; other < bands; ++other) {
            if (values[at(other, on)] == 0) continue;
            const auto start = std::max(value(low), values[at(other, low)]), end = std::min(value(high), values[at(other, high)]);
            if (start < end && !meets(start, end)) throw Error(ErrorCode::invalid, name_of(b) + " and " + name_of(other) + " overlap");
        }
    }
}

} // namespace kj::native::multiband_detail

namespace kj::native {
InstrumentProvider multiband() {
    InstrumentProvider provider{};
    provider.id = "kj.multiband";
    provider.name = "Multiband Dynamics";
    provider.schema = 1;
    provider.parameters = multiband_detail::parameters();
    provider.validate = multiband_detail::validate;
    provider.create_processor = multiband_detail::make_engine;
    provider.operations = multiband_detail::operations();
    provider.key_input = provider.in_place_changes = provider.timed_parameters = true;
    provider.listening = multiband_detail::listening();
    provider.readings = multiband_detail::readings();
    provider.signals = multiband_detail::signals();
    return provider;
}
} // namespace kj::native
