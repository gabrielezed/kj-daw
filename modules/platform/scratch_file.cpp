#include <kj/scratch_file.hpp>

#include <kj/foundation.hpp>
#include <kj/memory_budget.hpp>

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace kj {
namespace fs = std::filesystem;
namespace {
std::mutex folder_mutex;
fs::path chosen_folder;
constexpr std::size_t largest_transfer = std::size_t{64} * 1024 * 1024;

[[noreturn]] void refuse() {
    throw Error(ErrorCode::limit, "The disk for temporary files does not accept more audio. Check its free space");
}

fs::path random_file(const fs::path& folder) {
    std::random_device random;
    std::string name = "kj-audio-";
    for (int word = 0; word < 4; ++word) {
        auto bits = random();
        for (int i = 0; i < 8; ++i, bits >>= 4) name += "0123456789abcdef"[bits & 15];
    }
    return folder / (name + ".tmp");
}
} // namespace

fs::path scratch_folder() {
    {
        std::lock_guard lock(folder_mutex);
        if (!chosen_folder.empty()) return chosen_folder;
    }
#ifndef _WIN32
    // /tmp is often in memory, which is what these files are there to save.
    std::error_code error;
    if (const auto* chosen = std::getenv("TMPDIR"); (!chosen || !*chosen) && fs::is_directory("/var/tmp", error)) return "/var/tmp";
#endif
    return fs::temp_directory_path();
}

void override_scratch_folder(fs::path folder) {
    std::lock_guard lock(folder_mutex);
    chosen_folder = std::move(folder);
}

ScratchFile::ScratchFile(std::uint64_t bytes) {
    std::error_code error;
    fs::path folder;
    try { folder = scratch_folder(); } catch (const fs::filesystem_error&) { refuse(); }
    const auto space = fs::space(folder, error);
    if (error) refuse();
    if (space.available < scratch_reserve || space.available - scratch_reserve < bytes)
        throw Error(ErrorCode::limit, "This recording needs " + memory_text(bytes) + " on the disk for temporary files, which has " +
                        memory_text(space.available) + " free and keeps " + memory_text(scratch_reserve));
    const auto path = random_file(folder);
#ifdef _WIN32
    const auto file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) refuse();
    file_ = file;
#else
    file_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (file_ < 0) refuse();
    ::unlink(path.c_str());
#endif
}

ScratchFile::~ScratchFile() { close(); }

#ifdef _WIN32

void ScratchFile::close() noexcept {
    if (view_) UnmapViewOfFile(view_);
    if (mapping_) CloseHandle(mapping_);
    if (file_) CloseHandle(file_);
    view_ = nullptr;
    mapping_ = file_ = nullptr;
}

void ScratchFile::append(std::span<const std::byte> bytes) {
    while (!bytes.empty()) {
        DWORD count{};
        if (!WriteFile(file_, bytes.data(), static_cast<DWORD>(std::min(bytes.size(), largest_transfer)), &count, nullptr) || !count) refuse();
        bytes = bytes.subspan(count);
        written_ += count;
    }
}

void ScratchFile::seal() {
    mapping_ = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (mapping_) view_ = static_cast<const std::byte*>(MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, 0));
    if (!view_) refuse();
}

bool ScratchFile::read(std::uint64_t offset, std::span<std::byte> out) const noexcept {
    while (!out.empty()) {
        OVERLAPPED at{};
        at.Offset = static_cast<DWORD>(offset);
        at.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD count{};
        if (!ReadFile(file_, out.data(), static_cast<DWORD>(std::min(out.size(), largest_transfer)), &count, &at) || !count) return false;
        out = out.subspan(count);
        offset += count;
    }
    return true;
}

#else

void ScratchFile::close() noexcept {
    if (view_) ::munmap(const_cast<std::byte*>(view_), static_cast<std::size_t>(written_));
    if (file_ >= 0) ::close(file_);
    view_ = nullptr;
    file_ = -1;
}

void ScratchFile::append(std::span<const std::byte> bytes) {
    while (!bytes.empty()) {
        const auto count = ::write(file_, bytes.data(), std::min(bytes.size(), largest_transfer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) refuse();
        bytes = bytes.subspan(static_cast<std::size_t>(count));
        written_ += static_cast<std::uint64_t>(count);
    }
}

void ScratchFile::seal() {
    auto* view = ::mmap(nullptr, static_cast<std::size_t>(written_), PROT_READ, MAP_SHARED, file_, 0);
    if (view == MAP_FAILED) refuse();
    view_ = static_cast<const std::byte*>(view);
}

bool ScratchFile::read(std::uint64_t offset, std::span<std::byte> out) const noexcept {
    while (!out.empty()) {
        const auto count = ::pread(file_, out.data(), std::min(out.size(), largest_transfer), static_cast<off_t>(offset));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        out = out.subspan(static_cast<std::size_t>(count));
        offset += static_cast<std::uint64_t>(count);
    }
    return true;
}

#endif

} // namespace kj
