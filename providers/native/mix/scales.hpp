#pragma once

#include <kj/devices.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>

// Shared by the native effects: parameters in real units, and the conversion from schema 1, which stored
// every continuous parameter as a position from 0 to 1 along the same range (ADR-053).
namespace kj::native {

constexpr ParameterDescriptor quantity(std::string_view id, std::string_view label, std::string_view unit, double minimum,
                                       double maximum, double step, double initial, std::string_view help,
                                       ParameterScale scale = ParameterScale::linear) {
    ParameterDescriptor descriptor{id, label, unit, ParameterKind::continuous, minimum, maximum, step, initial};
    descriptor.description = help;
    descriptor.scale = scale;
    return descriptor;
}

template<const auto& parameters> const ParameterDescriptor* find_quantity(std::string_view id) {
    for (const auto& parameter : parameters)
        if (parameter.id == id && parameter.kind == ParameterKind::continuous) return &parameter;
    return nullptr;
}

template<const auto& parameters> DeviceState migrate_positions(const DeviceState& original) {
    auto state = original;
    if (state.schema != 1) throw Error(ErrorCode::missing, "Unsupported effect schema");
    state.schema = 2;
    for (auto& entry : state.parameters) {
        const auto* stored = std::get_if<double>(&entry.value);
        const auto* parameter = find_quantity<parameters>(entry.id);
        if (!parameter || !stored) continue;
        if (!(*stored >= 0 && *stored <= 1)) throw Error(ErrorCode::invalid, "Device parameter has an invalid type or value");
        entry.value = std::clamp(scale_value(parameter->scale, parameter->minimum, parameter->maximum, *stored),
                                 parameter->minimum, parameter->maximum);
    }
    return state;
}

template<const auto& parameters> int migrate_position(const DeviceState& written, std::string_view id, int value) {
    const auto* parameter = find_quantity<parameters>(id);
    if (written.schema != 1 || !parameter) return value;
    return automation_encode(*parameter, scale_value(parameter->scale, parameter->minimum, parameter->maximum,
                                                     static_cast<double>(value) / automation_normalized));
}

} // namespace kj::native
