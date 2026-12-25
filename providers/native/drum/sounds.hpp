#pragma once

#include "parameters.hpp"

#include <array>
#include <span>

namespace kj::native::drumming {

struct Setting { Id id; double value; };
struct Sound {
    std::string_view name;             // With its family, such as "House Kick".
    std::span<const Setting> settings; // What differs from the defaults.
};
struct Family {
    std::string_view name;
    std::span<const Sound> sounds;
};
std::span<const Family> families() noexcept;

// The number of a sound in `load-sound`. A family can grow without moving the others.
inline constexpr std::size_t family_size = 100;

DeviceState with_sound(const DeviceState& base, const Sound& sound);
std::span<const ParameterDescriptor> load_sound_arguments() noexcept;
DeviceState load_sound(const DeviceOperationContext& context);

} // namespace kj::native::drumming
