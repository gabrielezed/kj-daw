#pragma once

#include <kj/devices.hpp>
#include <kj/project_file.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

namespace kj {

class SampleLibrary;

inline constexpr std::size_t max_presets = 4096;
inline constexpr std::size_t max_preset_name_bytes = 160;

// ADR-079: one file per preset in a folder of the user. Every call reads the folder, so the desktop and the headless
// CLI can share it. IDs are random and survive renaming. Names are unique per device type.
class PresetLibrary final : public DevicePresets {
public:
    explicit PresetLibrary(std::filesystem::path folder); // Created by the first save.

    std::vector<PresetInfo> list() const; // By device type, then name. Files that are not readable presets are left out.
    PresetInfo info(std::string_view id) const;
    DevicePreset find(std::string_view id) const override;
    // The state must be complete for its provider. Bindings to project audio are left out; `sounds` names what they held.
    PresetInfo save(const std::string& name, bool effect, const DeviceState&, std::string_view build = {}, std::vector<PresetSound> sounds = {});
    void check_new(const std::string& name, const std::string& type) const; // Throws what `save` would for the name.
    PresetInfo rename(std::string_view id, const std::string& name);
    // Moves the file to the folder `Removed`, where the user can recover it.
    void remove(std::string_view id);

private:
    std::filesystem::path file(std::string_view id) const;
    void require_free_name(const std::string& name, const std::string& type, std::string_view except) const;
    std::filesystem::path folder_;
    // Listing decodes a file again only after it changed.
    struct Known { std::uintmax_t bytes{}; std::filesystem::file_time_type changed{}; std::optional<PresetInfo> info; };
    mutable std::mutex lock_;
    mutable std::map<std::string, Known, std::less<>> known_;
};

// ADR-121: saves the state of a device in `project` with the sounds that it plays. KJ's own folder of the sample library
// keeps one copy of each, also when the sound came from a folder that the user can disconnect.
PresetInfo save_device_preset(PresetLibrary&, SampleLibrary&, const std::string& name, bool effect, const Project&,
                              const DeviceState&, std::string_view build);

// ADR-080: preset files that other hosts read too, for device types whose provider supports them.
// The loaded provider of a device type, or an error that says why it has no preset files.
const InstrumentProvider& preset_file_provider(const DeviceCatalog&, std::string_view type);
// Pins a file and checks its extension, size and first bytes. Nothing else is read before the musician agrees.
LocalMediaFile open_preset_file(const InstrumentProvider&, const std::filesystem::path&, bool require_absolute = true);
// These two run on a worker thread, because a hosted device can take seconds to answer.
DeviceState read_preset_file(const InstrumentProvider&, const LocalMediaFile&);
std::vector<std::uint8_t> encode_preset_file(const InstrumentProvider&, const DevicePreset&);
void write_preset_file(const std::filesystem::path&, std::span<const std::uint8_t>, bool replace);

std::filesystem::path default_preset_folder(); // `KJ_PRESETS`, or the user's application data. Empty when neither is known.

} // namespace kj
