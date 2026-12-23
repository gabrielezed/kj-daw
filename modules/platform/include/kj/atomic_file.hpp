#pragma once

#include <kj/project_file.hpp>

#include <fstream>
#include <functional>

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

class AtomicFile {
public:
    AtomicFile(const OutputDestination&, bool replace, std::uint64_t expected_bytes);
    ~AtomicFile();
    AtomicFile(const AtomicFile&) = delete;
    AtomicFile& operator=(const AtomicFile&) = delete;

    std::ostream& stream() noexcept { return stream_; }
    // Ends the payload after this many bytes, at most the expected size, when it is sealed.
    void shorten(std::uint64_t bytes);
    const std::filesystem::path& seal();
    void publish(const std::function<void()>& before_replace = {});

private:
    OutputDestination destination_;
    PublicationDirectoryLock lock_;
    std::filesystem::path staging_;
    std::filesystem::path payload_;
    std::ofstream stream_;
    std::uint64_t expected_bytes_;
    bool sealed_{};
    void check_destination() const;
};

} // namespace kj
