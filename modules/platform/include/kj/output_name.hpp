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

} // namespace kj
