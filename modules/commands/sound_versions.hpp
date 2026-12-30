#pragma once

#include <kj/project.hpp>

#include <cstdint>
#include <functional>
#include <vector>

// VARIANT-001 (ADR-128): moves the sound of a channel between the project, where it is heard, and the versions that wait.
namespace kj {

class SoundEditor {
public:
    // `entity` makes an ID that a receipt lists. `device_type` names the instrument that plays a device state.
    SoundEditor(Project& project, std::function<std::uint64_t()> entity, std::function<std::string(const DeviceState&)> device_type);

    // Every channel of the project: the master, then tracks and groups.
    static std::vector<std::uint64_t> channels(const Project& project);
    // Keeps the sound of now under the variant that is active and goes on with an equal one, as the new variant.
    void try_variant(const std::vector<std::uint64_t>& channels, VariantId variant);
    // False when no channel has the variant.
    bool select_variant(const std::vector<std::uint64_t>& channels, VariantId variant);

    // After the instrument of a track changed from `before`. Its lanes sleep and those of the new one play, also in the
    // takes that wait. Lanes for an instrument that no sound of the track has any longer are gone.
    void change_lanes(Track& track, const std::string& before);
    void forget_lanes(Track& track);

private:
    void put_in(std::uint64_t channel, SoundContent content);

    Project& project_;
    std::function<std::uint64_t()> entity_;
    std::function<std::string(const DeviceState&)> device_type_;
};

// Changes the sounds that wait. `change` returns whether it changed the content that it got.
void edit_waiting_sounds(Project& project, const std::function<bool(std::uint64_t channel, SoundContent&)>& change);

} // namespace kj
