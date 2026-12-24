#pragma once

#include "internal.hpp"
#include "block_link.hpp"

namespace kj::vst3::isolation {

// Fixed-capacity fields are copied out of the mapping before use. Strings include
// their terminator and never borrow storage from a peer.
using Text = std::array<char, 161>;
struct Value {
    double scalar;
    U32 kind;
};
struct Field {
    Text id, label;
    Value initial;
    U32 steps;
    std::array<Text, 16> choices;
};
struct Preset {
    Header head;
    U32 bytes;
    std::array<std::uint8_t, device_max_opaque> data;
};
struct Description {
    Header head;
    U32 editor, count;
    Preset defaults;
    std::array<Field, device_max_descriptors> fields;
};
// ADR-078: a question for an inspection child. It reads every parameter, or finds the value that shows `text`.
struct Question {
    Header head;
    U32 match, parameter;
    Text text;
};
struct Display {
    Value value;
    Text text, initial, unit;
};
struct Answer {
    Header head;
    U32 count, refused;
    std::array<char, 512> reason; // Why no value shows the text.
    std::array<Display, device_max_descriptors> displays;
};
struct Override {
    Text id;
    Value value;
};
struct Changes {
    U32 count, clear;
    struct Change { Text id; double value; };
    std::array<Change, device_max_descriptors> entries;
};
template<std::size_t Size>
std::string_view read_text(const std::array<char, Size>& field) {
    const auto end = std::ranges::find(field, '\0');
    if (end == field.end()) throw Error(ErrorCode::format, "Unterminated plug-in metadata");
    return {field.data(), static_cast<std::size_t>(end - field.begin())};
}
inline ParameterValue decode(Value v) {
    if (!std::isfinite(v.scalar) || v.scalar < 0 || v.scalar > INT32_MAX)
        throw Error(ErrorCode::format, "Invalid plug-in parameter");
    if (v.kind == static_cast<U32>(ParameterKind::continuous) && v.scalar <= 1) return v.scalar;
    if (v.kind == static_cast<U32>(ParameterKind::boolean) && (v.scalar == 0 || v.scalar == 1)) return v.scalar != 0;
    if ((v.kind == static_cast<U32>(ParameterKind::integer) || v.kind == static_cast<U32>(ParameterKind::choice)) &&
        std::floor(v.scalar) == v.scalar) return static_cast<std::int32_t>(v.scalar);
    throw Error(ErrorCode::format, "Invalid plug-in parameter type or range");
}

std::shared_ptr<LockedBinary> pin_binary(const ScanEntry&);
std::unique_ptr<Description> describe_remote(const ScanEntry&);
DeviceState read_preset(const Preset&, const std::string&, U64 sequence);
std::unique_ptr<RetainedProcessor> remote_processor(const ScanEntry&, const DeviceState&, ProcessorSetup,
                                                   std::span<const ParameterDescriptor>,
                                                   std::function<void(const DeviceState&)>);
std::unique_ptr<DeviceInspector> remote_inspector(const ScanEntry&, const DeviceState&, std::span<const ParameterDescriptor>,
                                                  const std::function<void(const DeviceState&)>&);
} // namespace kj::vst3::isolation
