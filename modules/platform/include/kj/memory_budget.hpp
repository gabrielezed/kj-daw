#pragma once

#include <cstdint>
#include <string>

namespace kj {

inline constexpr std::uint64_t min_audio_memory_budget = std::uint64_t{2} * 1024 * 1024 * 1024;

// Physical memory of this computer, or 0 when the system does not say.
std::uint64_t physical_memory_bytes() noexcept;

// Memory that the recordings of all open projects and their history may take: half of the physical memory, at least 2 GiB.
std::uint64_t audio_memory_budget() noexcept;

// Tests lower the budget instead of allocating gigabytes. 0 returns to the computed one.
void override_audio_memory_budget(std::uint64_t bytes) noexcept;

// Rounded up for messages, for example "850 MiB" or "3.4 GiB".
std::string memory_text(std::uint64_t bytes);

} // namespace kj
