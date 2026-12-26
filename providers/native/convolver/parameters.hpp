#pragma once

#include "../mix/scales.hpp"
#include "response.hpp"

namespace kj::native::convolving {

enum Id : std::size_t { blend, delay_b, invert_b, start, length, auto_level, mix, level, count };

constexpr ParameterDescriptor toggle(std::string_view id, std::string_view label, bool initial, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::boolean, 0, 1, 1, initial};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}
constexpr ParameterDescriptor fixed(ParameterDescriptor descriptor) {
    descriptor.automatable = false;
    return descriptor;
}
constexpr auto parameters = [] {
    std::array<ParameterDescriptor, count> list{};
    list[blend] = quantity("blend", "Blend", "%", 0, 100, .1, 0., "From IR A to IR B. A slot that is alone always plays in full.");
    list[delay_b] = fixed(quantity("delay-b", "Delay B", "ms", -10, 10, .01, 0.,
        "Moves B against A, to align two microphones or to pull them apart. A negative value holds A back instead."));
    list[invert_b] = toggle("invert-b", "Invert B", false, "Turns B upside down. Try it when A and B together sound thin.");
    list[start] = fixed(quantity("start", "Start", "ms", 0, 100, .01, 0., "Skips the beginning of both files, such as the silence before the sound."));
    list[length] = fixed(quantity("length", "Length", "ms", 5, longest_seconds * 1000, .1, longest_seconds * 1000,
        "Shortens both files with a fade. A shorter room is drier and takes less CPU.", ParameterScale::logarithmic));
    list[auto_level] = toggle("auto-level", "Auto Level", true,
        "Makes all IRs about equally loud. It follows the file and never the sound that passes.");
    list[mix] = quantity("mix", "Mix", "%", 0, 100, .1, 100., "From the input to the processed sound. 100 suits a cabinet, less suits a room.");
    list[level] = quantity("level", "Output Level", "dB", -24, 24, .01, 0., "Level of the result.");
    for (const auto id : {blend, delay_b, invert_b, start, length}) list[id].group = "Response";
    for (const auto id : {auto_level, mix, level}) list[id].group = "Output";
    return list;
}();
constexpr std::array bindings{AudioBindingDescriptor{"ir-a", "IR A", false, 2}, AudioBindingDescriptor{"ir-b", "IR B", false, 2}};

inline double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

using Values = std::array<double, count>;
inline Values values_of(const DeviceState& state) {
    Values values{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto* stored = device_value(state, parameters[i].id);
        values[i] = number(stored ? *stored : parameters[i].initial);
    }
    return values;
}
// These make a new response. The others only mix what it gives.
constexpr bool shapes_response(std::size_t id) { return id == delay_b || id == invert_b || id == start || id == length || id == auto_level; }
inline Pair prepare_pair(std::span<const ResolvedAudioAsset> audio, double rate, const Values& values) {
    return prepare_pair(audio, rate, {values[start], values[length], values[auto_level] != 0}, values[delay_b], values[invert_b] != 0);
}

} // namespace kj::native::convolving
