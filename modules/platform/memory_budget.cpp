#include <kj/memory_budget.hpp>

#include <algorithm>
#include <atomic>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace kj {
namespace {
std::atomic<std::uint64_t> chosen{};
}

std::uint64_t physical_memory_bytes() noexcept {
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? status.ullTotalPhys : 0;
#else
    const auto pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(size) : 0;
#endif
}

std::uint64_t audio_memory_budget() noexcept {
    if (const auto bytes = chosen.load()) return bytes;
    static const auto computed = std::max(min_audio_memory_budget, physical_memory_bytes() / 2);
    return computed;
}

void override_audio_memory_budget(std::uint64_t bytes) noexcept { chosen = bytes; }

std::string memory_text(std::uint64_t bytes) {
    constexpr std::uint64_t mebibyte = 1024 * 1024, gibibyte = 1024 * mebibyte;
    if (bytes < gibibyte) return std::to_string((bytes + mebibyte - 1) / mebibyte) + " MiB";
    const auto tenths = (bytes * 10 + gibibyte - 1) / gibibyte;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " GiB";
}

} // namespace kj
