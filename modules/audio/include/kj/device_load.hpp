#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace kj {

// ADR-103: how much of the time available to the audio callback one device uses. 1 is all of it.
struct DeviceLoad {
    float average{}; // Over the last second of playback.
    float worst{};   // The heaviest callback of the last ten seconds.
};

// Measures one device of the live mix. One audio thread writes without waiting or allocating, any thread reads.
// The windows count playback, so a reading stays as it was while nothing plays.
class LoadMeter {
public:
    // Every callback, also one in which the device has nothing to do. Later blocks of the same callback change nothing.
    void begin(std::uint64_t callback, std::uint64_t available_nanos) noexcept {
        if (callback == callback_) return;
        close();
        callback_ = callback;
        available_ = available_nanos;
        spent_ = 0;
    }
    void add(std::uint64_t nanos) noexcept { spent_ += nanos; }
    // Empty until the device has been measured for a tenth of a second.
    std::optional<DeviceLoad> read() const noexcept {
        const auto bits = published_.load(std::memory_order_relaxed);
        if (bits == none) return {};
        return DeviceLoad{std::bit_cast<float>(static_cast<std::uint32_t>(bits)),
                          std::bit_cast<float>(static_cast<std::uint32_t>(bits >> 32))};
    }

private:
    static constexpr std::uint64_t none = ~std::uint64_t{}; // Two NaNs, which are never published.
    static constexpr float part_nanos = 1e8f;
    static constexpr std::size_t average_parts = 10, worst_parts = 100;
    struct Part { float spent{}, available{}, worst{}; };

    void close() noexcept {
        if (!available_) return;
        auto& part = parts_[at_];
        const auto spent = static_cast<float>(spent_), available = static_cast<float>(available_);
        part.spent += spent;
        part.available += available;
        part.worst = std::max(part.worst, spent / available);
        if (part.available < part_nanos) return;
        Part recent;
        for (std::size_t i = 0; i < average_parts; ++i) {
            const auto& earlier = parts_[(at_ + worst_parts - i) % worst_parts];
            recent.spent += earlier.spent;
            recent.available += earlier.available;
        }
        for (const auto& earlier : parts_) recent.worst = std::max(recent.worst, earlier.worst);
        published_.store(std::bit_cast<std::uint32_t>(recent.spent / recent.available) |
                         (std::uint64_t{std::bit_cast<std::uint32_t>(recent.worst)} << 32), std::memory_order_relaxed);
        at_ = (at_ + 1) % worst_parts;
        parts_[at_] = {};
    }

    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::array<Part, worst_parts> parts_{};
    std::size_t at_{};
    std::uint64_t callback_{}, available_{}, spent_{};
    std::atomic<std::uint64_t> published_{none};
};

} // namespace kj
