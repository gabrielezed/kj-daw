#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace kj {

// A private temporary file on the disk (ADR-130). It has no name to clean up: the system frees it with the handle, also
// after a crash. Write it once from start to end, then `seal` it. Reading it afterwards needs no lock.
class ScratchFile {
public:
    // Checks that `bytes` fit and leave room for the rest of the system. Throws ErrorCode::limit otherwise.
    explicit ScratchFile(std::uint64_t bytes);
    ~ScratchFile();
    ScratchFile(const ScratchFile&) = delete;
    ScratchFile& operator=(const ScratchFile&) = delete;

    void append(std::span<const std::byte>);
    void seal(); // Maps the file for reading.
    std::span<const std::byte> bytes() const noexcept { return {view_, view_ ? static_cast<std::size_t>(written_) : 0}; }
    // Copies through the file and not the mapping, so that a disk error is a result and not a fault.
    bool read(std::uint64_t offset, std::span<std::byte>) const noexcept;

private:
    void close() noexcept;
#ifdef _WIN32
    void* file_{};
    void* mapping_{};
#else
    int file_{-1};
#endif
    const std::byte* view_{};
    std::uint64_t written_{};
};

// Free space that scratch files leave on their disk.
inline constexpr std::uint64_t scratch_reserve = std::uint64_t{1024} * 1024 * 1024;
// Where scratch files go. Never a file system in memory by choice: /var/tmp unless TMPDIR says otherwise.
std::filesystem::path scratch_folder();
// Tests choose a folder. An empty path returns to the system's.
void override_scratch_folder(std::filesystem::path);

} // namespace kj
