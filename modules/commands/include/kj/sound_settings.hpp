#pragma once

#include <kj/devices.hpp>
#include <kj/project.hpp>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

// VARIANT-004 (ADR-133): the single settings of a sound, so that a change can be sent to the other versions.
namespace kj {

// What a setting holds. Nothing when the sound does not have it. Text describes what is more than one value.
using SettingValue = std::variant<std::monostate, bool, std::int64_t, double, std::string>;

// Settings have names inside a channel: "gain", "pan", "polarity", "output", "effects-bypass", "instrument",
// "instrument/parameter/ID", "send/GROUP", "insert/SLOT" for a whole effect, "insert/SLOT/bypass", "insert/SLOT/key",
// "insert/SLOT/settings" for everything inside it, "insert/SLOT/parameter/ID", "insert-order" and "automation/SLOT/PARAMETER".
struct SettingDifference {
    std::string setting;
    SettingValue here, there;
};
// The settings that differ. Labels and preset names are not settings.
std::vector<SettingDifference> sound_differences(const SoundContent& here, const SoundContent& there, const DeviceCatalog& devices);

// Gives `to` these settings of `from`. What it does not name stays. Throws when a setting has no place in `to`.
void copy_settings(SoundContent& to, const SoundContent& from, std::span<const std::string> settings, const DeviceCatalog& devices);

// The sound of a channel in one of its versions, or null when it has no such version. A channel without versions has none.
std::optional<SoundContent> sound_in_version(const Project& project, std::uint64_t channel, VariantId variant);

// A setting that plays now and differs in another version of the same channel.
struct SoundChange {
    std::uint64_t channel{};
    VariantId variant;
    SettingDifference difference;
    // The other version has a value that this one had before, so nobody chose it there. Otherwise it was set on purpose,
    // or the change is older than the undo steps.
    bool behind{};
    std::optional<std::size_t> steps{}; // How many undo steps ago it changed here, 1 for the last. None when it is older.
};
// Of these channels, in the order of the project with the master first. `earlier` holds the undo steps, the last one at the end.
std::vector<SoundChange> sound_changes(const Project& now, std::span<const std::shared_ptr<const Project>> earlier,
                                       std::span<const std::uint64_t> channels, const DeviceCatalog& devices);

} // namespace kj
