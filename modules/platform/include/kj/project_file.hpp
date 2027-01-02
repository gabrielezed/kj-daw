#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kj {

// Publication paths use a canonical parent and a single regular-file name.
std::filesystem::path project_target(const std::filesystem::path& path);
bool regular_file_exists(const std::filesystem::path& path);
using PublicationStamp = std::array<std::uint64_t, 6>;
std::optional<PublicationStamp> publication_stamp(const std::filesystem::path&);
void validate_recovery_directory(const std::filesystem::path& path);

// Pinned, symlink-free regular local file opened for bounded inspection and TOCTOU-safe reading.
class LocalMediaFile {
public:
    static LocalMediaFile open(const std::filesystem::path& path, std::size_t limit, bool require_absolute = false);
    LocalMediaFile();
    ~LocalMediaFile();
    LocalMediaFile(LocalMediaFile&&) noexcept;
    LocalMediaFile& operator=(LocalMediaFile&&) noexcept;
    LocalMediaFile(const LocalMediaFile&) = delete;
    LocalMediaFile& operator=(const LocalMediaFile&) = delete;

    explicit operator bool() const noexcept;
    const std::filesystem::path& path() const;
    std::uint64_t size() const;
    std::vector<std::uint8_t> peek(std::size_t max_bytes) const;
    std::vector<std::uint8_t> read_all() const;
    void close() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Whether LocalMediaFile can read files of this folder: not a network share.
bool on_local_drive(const std::filesystem::path& folder);
// False for a cloud file that Windows would download first.
bool stored_locally(const std::filesystem::path& file);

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

// Short, cooperative commit lock for non-project output in a local directory.
class PublicationDirectoryLock {
public:
    explicit PublicationDirectoryLock(const std::filesystem::path&);
    ~PublicationDirectoryLock();
    PublicationDirectoryLock(const PublicationDirectoryLock&) = delete;
    PublicationDirectoryLock& operator=(const PublicationDirectoryLock&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Keeps the first `keep` bytes of an existing file, writes these after them and flushes.
void append_local_file(const std::filesystem::path&, std::uint64_t keep, std::span<const std::uint8_t>);
void flush_project_file(const std::filesystem::path& path);
void flush_project_directory(const std::filesystem::path& path);
// Renames a staged file atomically. With replace false it throws conflict when the target exists.
void publish_project_file(const std::filesystem::path& staged, const std::filesystem::path& target,
                          bool replace);
// Renames a staged directory on one volume. Throws conflict when the target exists.
void publish_project_folder(const std::filesystem::path& staged, const std::filesystem::path& target);

} // namespace kj
