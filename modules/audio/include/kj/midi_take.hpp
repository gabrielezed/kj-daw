#pragma once

#include <kj/live_midi.hpp>
#include <kj/midi_performance.hpp>
#include <algorithm>


namespace kj {

// A single writer publishes immutable prefixes. The UI can draw the newest
// notes without reading the writer's cursor or converting time at GUI rate.
class MidiCapture {
    static_assert(std::atomic<std::size_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free &&
                  std::atomic<std::uint64_t>::is_always_lock_free);
public:
    struct Entry {
        std::uint64_t frame, token;
        ProcessorEventKind kind;
        unsigned pitch, value;
        bool on;
    };
    explicit MidiCapture(std::size_t capacity = 262144) : storage(capacity) {}
    void begin(std::uint64_t now, unsigned rate, std::uint64_t delay) noexcept {
        stamp = now;
        frequency = rate;
        latency = delay;
        arrival(now);
    }
    // The final callback drains the preceding interval even if Stop came
    // between callbacks. Exclude events played after the stop request.
    void finish(std::uint64_t now, std::uint64_t stop) noexcept {
        stamp = now;
        cutoff = stop;
        arrival(stop);
        end.store(at);
    }
    void arrival(std::uint64_t us) noexcept {
        const auto age = (stamp - std::min(stamp, us)) / 1'000'000 * frequency +
            ((stamp - std::min(stamp, us)) % 1'000'000 * frequency + 500'000) / 1'000'000;
        at = elapsed - std::min(elapsed, latency + age);
        before = age > elapsed || (cutoff && us > cutoff);
    }
    void append(const ProcessorEvent& event) noexcept {
        if (before) return;
        if (used == storage.size()) { full.store(true); return; }
        storage[used++] = {at, event.occurrence, event.kind, event.pitch, event.velocity, event.on};
    }
    void advance(std::uint64_t frames) noexcept {
        elapsed += frames;
        if (!cutoff) end.store(elapsed - std::min(elapsed, latency));
        published.store(used);
    }
    std::span<const Entry> events() const noexcept { return std::span(storage).first(published.load()); }
    std::atomic<bool> full{};
    std::atomic<std::uint64_t> end{};
private:
    std::vector<Entry> storage;
    std::atomic<std::size_t> published{};
    std::size_t used{};
    std::uint64_t elapsed{}, stamp{}, latency{}, at{}, cutoff{};
    unsigned frequency{};
    bool before{};
};

// Control thread only. Positions are relative to the punch point, or to
// pattern zero. Held notes reattack on each wrap. All passes share one lane.
MidiPerformance finish_midi(const MidiCapture&, const TempoIndex&, Tick origin, Tick loop = {});

} // namespace kj
