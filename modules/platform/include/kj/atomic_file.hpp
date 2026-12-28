#pragma once

#include <kj/project_file.hpp>

#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace kj {

class OutputDestination {
public:
    explicit OutputDestination(const std::filesystem::path&);
    const std::filesystem::path& path() const noexcept { return path_; }
    bool exists() const noexcept { return stamp_.has_value(); }

private:
    friend class AtomicFile;
    std::filesystem::path path_;
    std::optional<PublicationStamp> stamp_;
};

// A file being written inside a staging directory, which its owner publishes and cleans up.
class StagedFile {
public:
    StagedFile(std::filesystem::path payload, std::uint64_t expected_bytes);

    std::ostream& stream() noexcept { return stream_; }
    const std::filesystem::path& payload_path() const noexcept { return payload_; }
    std::filesystem::path staging_directory() const { return payload_.parent_path(); }
    // Ends the payload after this many bytes, at most the expected size, when it is sealed.
    void shorten(std::uint64_t bytes);
    // Closes the stream, checks the exact expected length and flushes the payload.
    const std::filesystem::path& seal();
    // Closes the stream, verifies a non-empty write and flushes the payload for variable-length formats.
    const std::filesystem::path& seal_variable();
    bool sealed() const noexcept { return sealed_; }

private:
    std::filesystem::path payload_;
    std::ofstream stream_;
    std::uint64_t expected_bytes_;
    bool sealed_{};
};

class AtomicFile {
public:
    AtomicFile(const OutputDestination&, bool replace, std::uint64_t expected_bytes);
    ~AtomicFile();
    AtomicFile(const AtomicFile&) = delete;
    AtomicFile& operator=(const AtomicFile&) = delete;

    StagedFile& file() noexcept { return *file_; }
    std::ostream& stream() noexcept { return file_->stream(); }
    void shorten(std::uint64_t bytes) { file_->shorten(bytes); }
    const std::filesystem::path& seal() { return file_->seal(); }
    void publish(const std::function<void()>& before_replace = {});

private:
    OutputDestination destination_;
    PublicationDirectoryLock lock_;
    std::filesystem::path staging_;
    std::optional<StagedFile> file_;
    void check_destination() const;
};

// A new folder of files that appears complete or not at all. It never replaces or joins an existing one.
class AtomicFolder {
public:
    // The canonical target of a new folder. Throws conflict when something has this name already.
    static std::filesystem::path target(const std::filesystem::path&);

    AtomicFolder(const std::filesystem::path& target, std::uint64_t expected_bytes);
    ~AtomicFolder();
    AtomicFolder(const AtomicFolder&) = delete;
    AtomicFolder& operator=(const AtomicFolder&) = delete;

    // `name` is one plain file name, unique in this folder without regard to case.
    StagedFile& add(const std::string& name, std::uint64_t expected_bytes);
    // Every file must be sealed.
    void publish(const std::function<void()>& before_publish = {});

private:
    std::filesystem::path target_;
    PublicationDirectoryLock lock_;
    std::filesystem::path staging_;
    std::vector<std::unique_ptr<StagedFile>> files_;
};

} // namespace kj
