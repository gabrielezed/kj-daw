#pragma once

#include <kj/project.hpp>

#include <filesystem>
#include <iosfwd>

namespace kj {

inline constexpr unsigned project_format_version = 1;

Project read_project(std::istream& stream);
void write_project(std::ostream& stream, const Project& project);
Project load_project(const std::filesystem::path& path);
void save_project(const std::filesystem::path& path, const Project& project);

} // namespace kj
