#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace kj {

inline constexpr std::size_t max_output_name_bytes = 120;

// Checks a file name proposed by a remote client (ADR-051) and appends the extension when it is absent.
// The name must be one plain component that every supported platform can store. Throws invalid.
std::string output_file_name(std::string_view proposed, std::string_view extension);

// The first free path in the folder: "Name.ext", then "Name 2.ext" and so on. Leftover companion folders of a
// project also count as taken. Never returns an existing file.
std::filesystem::path available_output(const std::filesystem::path& folder, const std::string& file_name);

// The same for a new folder: "Name", then "Name 2" and so on.
std::filesystem::path available_folder(const std::filesystem::path& parent, const std::string& name);

// Creates that new folder and the parents it needs. Throws conflict when something has taken the name.
void create_new_folder(const std::filesystem::path& folder);

// Whether a KJ project lies directly in the folder. A folder that cannot be read counts as one that has a project.
bool holds_project(const std::filesystem::path& folder);

// Turns any text into a part of a file name that every supported platform can store, at most this many bytes long and
// cut between characters. Empty when nothing is left.
std::string file_name_part(std::string_view text, std::size_t max_bytes);

} // namespace kj
