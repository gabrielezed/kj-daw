#pragma once

#include "isolation.hpp"

namespace kj::hosting {
// Everything a disposable child needs to identify one class in one already fingerprinted module.
struct PluginTarget {
    PluginFormat format{PluginFormat::vst3};
    std::string type;          // Stable device type, e.g. vst3.<hex> or clap.<id>
    std::string path;          // Module or bundle path given to the child
    std::string binary;        // Resolved x64 binary, hashed and pinned before launch
    std::string fingerprint;   // SHA-256 of that binary
    std::string plugin_id;     // VST3 class ID (32 hex) or CLAP plug-in id
    std::int64_t format_uid{}; // VST3 numeric uniqueId; zero for CLAP
    bool instrument{};
    std::string processor_role, editor_role, probe_role;
};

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
    // Generic descriptor bounds for formats whose parameters are plain values.
    // VST3 uses the normalized fields above.
    double minimum, maximum, step;
    U32 scale, flags; // flags bit 0: automatable
    U32 module_bytes;
    Text module;
    Text unit;
};
inline constexpr U32 field_automatable = 1;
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
    struct Change { Text id; Value value; };
    std::array<Change, device_max_descriptors> entries;
};
template<std::size_t Size>
std::string_view read_text(const std::array<char, Size>& field) {
    const auto end = std::ranges::find(field, '\0');
    if (end == field.end()) throw Error(ErrorCode::format, "Unterminated plug-in metadata");
    return {field.data(), static_cast<std::size_t>(end - field.begin())};
}
inline ParameterValue decode(Value v) {
    if (!std::isfinite(v.scalar))
        throw Error(ErrorCode::format, "Invalid plug-in parameter");
    if (v.kind == static_cast<U32>(ParameterKind::continuous)) return v.scalar;
    if (v.kind == static_cast<U32>(ParameterKind::boolean) && (v.scalar == 0 || v.scalar == 1)) return v.scalar != 0;
    if ((v.kind == static_cast<U32>(ParameterKind::integer) || v.kind == static_cast<U32>(ParameterKind::choice)) &&
        v.scalar >= INT32_MIN && v.scalar <= INT32_MAX && std::floor(v.scalar) == v.scalar)
        return static_cast<std::int32_t>(v.scalar);
    throw Error(ErrorCode::format, "Invalid plug-in parameter type or range");
}
inline Value encode_value(const ParameterValue& value) {
    const auto kind = std::holds_alternative<bool>(value) ? ParameterKind::boolean :
        std::holds_alternative<double>(value) ? ParameterKind::continuous : ParameterKind::integer;
    return {std::visit([](auto item) { return static_cast<double>(item); }, value), static_cast<U32>(kind)};
}
inline void put_text(Text& destination, std::string_view value) {
    if (value.size() >= destination.size()) throw Error(ErrorCode::format, "Plug-in metadata exceeds field limit");
    std::ranges::copy(value, destination.begin());
    destination[value.size()] = 0;
}
} // namespace kj::hosting
