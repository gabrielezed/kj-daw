#pragma once

#include <filesystem>
#include <fstream>

namespace kj {

class AtomicFile {
public:
    explicit AtomicFile(const std::filesystem::path& target);
    ~AtomicFile();
    AtomicFile(const AtomicFile&) = delete;
    AtomicFile& operator=(const AtomicFile&) = delete;

    std::ostream& stream() noexcept { return stream_; }
    void publish();

private:
    std::filesystem::path target_;
    std::filesystem::path staging_;
    std::filesystem::path payload_;
    std::ofstream stream_;
};

} // namespace kj
