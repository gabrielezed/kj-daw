#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace kj {

// Publication paths use a canonical parent and a single regular-file name.
std::filesystem::path project_target(const std::filesystem::path& path);
bool regular_file_exists(const std::filesystem::path& path);
void validate_recovery_directory(const std::filesystem::path& path);
std::vector<std::uint8_t> read_local_file(const std::filesystem::path&, std::size_t limit);
void write_new_local_file(const std::filesystem::path&, std::span<const std::uint8_t>);
void reject_managed_output(const std::filesystem::path&);

class ProjectWriterLock {
public:
    explicit ProjectWriterLock(const std::filesystem::path& path);
    ~ProjectWriterLock();
    ProjectWriterLock(const ProjectWriterLock&) = delete;
    ProjectWriterLock& operator=(const ProjectWriterLock&) = delete;

    const std::string& identity() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

void flush_project_file(const std::filesystem::path& path);
void flush_project_directory(const std::filesystem::path& path);
void publish_project_file(const std::filesystem::path& staged, const std::filesystem::path& target,
                          bool replace);

} // namespace kj
