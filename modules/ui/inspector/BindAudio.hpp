#pragma once

#include <kj/session.hpp>

#include <vector>

namespace kj::ui {

// Puts audio on a track instrument. A binding whose audio is silent at the present setting gets its declared level too, so
// that a sound just loaded is heard. Both belong to one undo step.
inline std::vector<Command> bind_audio(const DeviceCatalog& devices, const Track& track, const AudioBindingDescriptor& binding, AudioAssetId asset) {
    std::vector<Command> commands{BindDeviceAudio{track.id, std::string(binding.id), asset}};
    const auto* provider = devices.resolve(track.instrument);
    if (!asset.value || binding.level.empty() || !provider) return commands;
    const auto found = std::ranges::find(provider->parameters, binding.level, &ParameterDescriptor::id);
    const auto state = devices.effective(track.instrument);
    const auto* value = device_value(state, binding.level);
    if (found != provider->parameters.end() && value && std::get<double>(*value) <= found->minimum)
        commands.emplace_back(SetDeviceParameter{track.id, std::string(binding.level), found->maximum});
    return commands;
}

} // namespace kj::ui
