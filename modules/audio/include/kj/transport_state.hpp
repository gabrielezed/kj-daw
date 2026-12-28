#pragma once

#include <kj/foundation.hpp>
#include <atomic>

namespace kj {

enum class TransportMode { stopped, playing, paused, ended };
enum class TransportAction { play, pause, stop, seek };
enum class TransportError { none, outside_extent, empty, device, plan, recording };

struct RuntimeCommand {
    TransportAction action;
    Tick position{};
};

struct TransportPosition {
    Tick tick{};
    TransportMode mode{};
    bool processed{};
    std::uint32_t generation{};
    bool operator==(const TransportPosition&) const = default;
};

// Position, control generation and playback mode share one atomic word.
// The callback tries one publication and drops it if control has intervened.
class TransportCursor {
public:
    TransportPosition read() const noexcept { return decode(word.load()); }

    template<class Change>
    bool control(Change change) noexcept {
        auto observed = word.load();
        for (;;) {
            const auto prior = decode(observed);
            auto next = prior;
            change(next);
            if (prior == next) return false;
            next.generation = prior.generation + 1;
            if (word.compare_exchange_weak(observed, encode(next))) return true;
        }
    }

    bool publish(TransportPosition prior, Tick tick, bool ended) noexcept {
        auto expected = encode(prior);
        prior.tick = tick;
        prior.processed = true;
        if (ended) prior.mode = TransportMode::ended;
        return word.compare_exchange_strong(expected, encode(prior));
    }

private:
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(max_tick < (std::int64_t{1} << 30));
    std::atomic<std::uint64_t> word{};

    static std::uint64_t encode(TransportPosition position) noexcept {
        return static_cast<std::uint64_t>(position.tick.value) |
            (static_cast<std::uint64_t>(position.mode) << 30) |
            (static_cast<std::uint64_t>(position.processed) << 32) |
            (static_cast<std::uint64_t>(position.generation & 0x7fffffffu) << 33);
    }

    static TransportPosition decode(std::uint64_t value) noexcept {
        return {{static_cast<std::int64_t>(value & 0x3fffffffu)},
            static_cast<TransportMode>((value >> 30) & 3u), ((value >> 32) & 1u) != 0,
            static_cast<std::uint32_t>(value >> 33)};
    }
};

} // namespace kj
