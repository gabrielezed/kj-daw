#pragma once

#include <kj/devices.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

namespace kj {

inline constexpr std::size_t max_presets = 4096;
inline constexpr std::size_t max_preset_name_bytes = 160;

// ADR-076: one file per preset in a folder of the user. Every call reads the folder, so the desktop and the headless
// CLI can share it. IDs are random and survive renaming. Names are unique per device type.
class PresetLibrary final : public DevicePresets {
public:
    explicit PresetLibrary(std::filesystem::path folder); // Created by the first save.

    std::vector<PresetInfo> list() const; // By device type, then name. Files that are not readable presets are left out.
    PresetInfo info(std::string_view id) const;
    DevicePreset find(std::string_view id) const override;
    // The state must be complete for its provider. Bindings to project audio are left out.
    PresetInfo save(const std::string& name, bool effect, const DeviceState&, std::string_view build = {});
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

std::filesystem::path default_preset_folder(); // `KJ_PRESETS`, or the user's application data. Empty when neither is known.

} // namespace kj
