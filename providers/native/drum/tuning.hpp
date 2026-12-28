#pragma once

#include "parameters.hpp"

#include <cstdint>
#include <optional>
#include <vector>

// #229: moves the tone of a drum to the root or the fifth of a key.
namespace kj::native::drumming {

struct Tuning {
    int note;         // MIDI note, 60 is C4.
    bool fifth;       // Otherwise the root of the key.
    double frequency; // Of the note, at A4 = 440 Hz.
    double cents;     // From the present pitch of the tone to it.
};
// The root or fifth nearest to the tone, or nothing when the drum has no clear tone. `key` counts semitones from C.
std::optional<Tuning> tuning_for(const Values& values, int key) noexcept;

std::span<const ParameterDescriptor> key_arguments() noexcept;
std::span<const ParameterDescriptor> tuning_results() noexcept;
DeviceState tune_to_key(const DeviceOperationContext& context);
std::vector<DeviceParameter> key_tuning(const DeviceOperationContext& context);

} // namespace kj::native::drumming
