#pragma once

#include <kj/project.hpp>
#include <kj/records.hpp>

#include <filesystem>
#include <span>
#include <string_view>

namespace kj {

// Where the storage fault tests stop a save, or look at the files that a crash would leave.
#ifdef KJ_PERSISTENCE_TEST
void storage_checkpoint(std::string_view);
#else
inline void storage_checkpoint(std::string_view) noexcept {}
#endif

// The largest project document that KJ reads or writes.
inline constexpr std::size_t max_project_bytes = (2 * max_entities + 2 * max_timing_points + max_audio_assets + 4)
    * (max_record_bytes + 1);

// The managed audio objects stored beside a project file.
std::filesystem::path asset_directory(std::filesystem::path project);
// Loads the audio of a decoded project. The first folder that holds a valid object provides it.
void resolve_assets(Project& project, std::span<const std::filesystem::path> folders);

// The folder KJ/NAME in the user's application data, or the one that an environment variable names. `local` keeps it on
// this computer instead of roaming with the user. Empty when the environment names no user folder.
std::filesystem::path user_folder(const char* variable, const char* name, bool local);

} // namespace kj
