#pragma once

#include <kj/project.hpp>

#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>

namespace kj {

inline constexpr unsigned project_format_version = 10;

Project read_project(std::istream& stream, unsigned* format = nullptr);
void write_project(std::ostream& stream, const Project& project);
Project load_project(const std::filesystem::path& path);
void save_project(const std::filesystem::path& path, const Project& project);

struct ProjectRecovery {
    std::optional<Project> saved;
    std::optional<Project> candidate;
    bool interrupted{};
    unsigned saved_format{};
};

// Holds publication ownership until closed. Uncoordinated reads can still use load_project.
class ProjectStorage {
public:
    explicit ProjectStorage(const std::filesystem::path& path);
    ~ProjectStorage();
    ProjectStorage(const ProjectStorage&) = delete;
    ProjectStorage& operator=(const ProjectStorage&) = delete;

    const std::filesystem::path& path() const;
    ProjectRecovery open() const;
    void save(const Project& project);
    Project publish_candidate();
    Project keep_saved();
    void copy_candidate(const std::filesystem::path& destination);
    void restore_asset(AudioAssetId, const std::shared_ptr<const AudioAssetContent>&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kj
