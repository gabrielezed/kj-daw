#pragma once

#include <kj/devices.hpp>
#include <array>
#include <memory>
#include <span>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <chrono>
#include <thread>
#include <utility>

namespace kj {

// Observe consecutive device blocks, including silence. Reset when restarting
// the device. Keep fractional microseconds across callbacks.
class MidiPresentationTime {
    double start{}, next{}, period{}, correction{};
public:
    bool observe(std::uint64_t arrival, unsigned frames, unsigned rate) noexcept {
        period = 1'000'000.0 / rate;
        const double now = static_cast<double>(arrival);
        const bool jump = next != 0 && std::abs(now - next) > std::max(2000.0, frames * period);
        correction = jump ? now - next : 0;
        start = next == 0 || jump ? now : next + (now - next) / 16;
        next = start + frames * period;
        return jump;
    }

    std::int64_t adjustment() const noexcept { return std::llround(correction); }

    std::int64_t deadline(std::int64_t relative_frame, unsigned compensation,
                          unsigned latency, int offset_ms) const noexcept {
        return std::llround(start + (static_cast<double>(relative_frame) + compensation + latency) * period)
             + 1000LL * offset_ms;
    }
};

struct MidiPacket {
    std::uint8_t status, first, second;
    unsigned size() const noexcept {
        const auto kind = status >> 4;
        return status >= 0xf8 ? 1u : (kind == 12 || kind == 13 ? 2u : 3u);
    }
    bool operator==(const MidiPacket&) const = default;
};

// Only channel traffic enters this filter. A keyboard may echo Note Off
// as Note On with velocity zero, or supply a different release velocity.
class MidiEchoFilter {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::array<std::atomic<std::uint64_t>, 256> recent{};
    std::atomic<unsigned> next{};
    static std::uint64_t key(MidiPacket packet) noexcept {
        if ((packet.status >> 4) == 8 || ((packet.status >> 4) == 9 && packet.second == 0)) {
            packet.status = static_cast<std::uint8_t>(0x80 | (packet.status & 15));
            packet.second = 0;
        }
        return (std::uint64_t{packet.status} << 16) | (std::uint64_t{packet.first} << 8) | packet.second;
    }
public:
    void remember(MidiPacket packet, std::uint64_t now) noexcept {
        if (packet.status >= 0xf0) return;
        recent[next.fetch_add(1, std::memory_order_relaxed) % recent.size()].store(
            (now << 24) | key(packet), std::memory_order_release);
    }
    bool echoed(MidiPacket packet, std::uint64_t now) const noexcept {
        const auto message = key(packet);
        for (const auto& item : recent) {
            const auto entry = item.load(std::memory_order_acquire);
            if ((entry & 0xffffff) == message && ((now - (entry >> 24)) & 0xffffffffffULL) < 30000) return true;
        }
        return false;
    }
};

// One guard per input. An accepted attack owns its release even if an
// identical release was recently sent to an output.
class MidiInputEchoGuard {
    std::array<std::array<unsigned, 128>, 16> held{};
public:
    bool echoed(const MidiEchoFilter& history, MidiPacket packet, std::uint64_t now) noexcept {
        const auto kind = packet.status >> 4;
        if ((kind == 8 || kind == 9) && packet.first < 128) {
            auto& key = held[packet.status & 15][packet.first];
            const bool off = kind == 8 || packet.second == 0;
            if (off && key) { --key; return false; }
            if (history.echoed(packet, now)) return true;
            if (!off && key < 65535) ++key;
            return false;
        }
        return history.echoed(packet, now);
    }
    void reset() noexcept { held = {}; }
};

inline MidiPacket output_message(unsigned channel, ProcessorEvent event) noexcept {
    const auto value = static_cast<std::uint8_t>(event.velocity & 127);
    const auto key = static_cast<std::uint8_t>(event.pitch);
    auto status = [channel](unsigned base) { return static_cast<std::uint8_t>(base + channel - 1); };
    switch (event.kind) {
    case ProcessorEventKind::controller: return {status(0xb0), key, value};
    case ProcessorEventKind::pressure: return {status(0xd0), value, 0};
    case ProcessorEventKind::pitch_bend:
        return {status(0xe0), value, static_cast<std::uint8_t>(event.velocity >> 7)};
    case ProcessorEventKind::note: return {status(event.on ? 0x90u : 0x80u), key, value};
    }
    return {};
}

// One audio producer and one dedicated consumer per endpoint. Scheduled
// packets must arrive in deadline order. Only the consumer touches voices.
template<std::size_t Capacity = 512>
class MidiOutbox {
public:
    // Each route has separate scheduled and played keys, including when
    // both trigger the same pitch in one block.
    static constexpr unsigned routes = 64;
    static constexpr unsigned live_slot(unsigned slot) noexcept { return routes + slot; }
private:
    static_assert(Capacity > 0 && std::atomic<std::uint64_t>::is_always_lock_free &&
                  std::atomic<std::int64_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
    struct Entry {
        std::uint64_t generation, epoch;
        std::int64_t adjustment;
        unsigned slot;
        std::int64_t due;
        MidiPacket packet;
    };
    struct Queue {
        std::array<Entry, Capacity> entries{};
        std::atomic<std::uint64_t> head{}, tail{};
        bool push(Entry item) noexcept {
            const auto index = tail.load(std::memory_order_relaxed);
            if (index - head.load(std::memory_order_acquire) == Capacity) return false;
            entries[index % Capacity] = item;
            tail.store(index + 1, std::memory_order_release);
            return true;
        }
        const Entry* peek() const noexcept {
            const auto index = head.load(std::memory_order_relaxed);
            return index == tail.load(std::memory_order_acquire) ? nullptr : &entries[index % Capacity];
        }
        void pop() noexcept { head.fetch_add(1, std::memory_order_release); }
    } live;
    struct ClockEntry { std::uint64_t epoch; std::int64_t adjustment, due, tick; MidiPacket packet; };
    struct ClockQueue {
        std::array<ClockEntry, Capacity> entries{};
        std::atomic<std::uint64_t> head{}, tail{};
        bool push(ClockEntry item) noexcept {
            const auto index = tail.load(std::memory_order_relaxed);
            if (index - head.load(std::memory_order_acquire) == Capacity) return false;
            entries[index % Capacity] = item;
            tail.store(index + 1, std::memory_order_release);
            return true;
        }
        const ClockEntry* peek() const noexcept {
            const auto index = head.load(std::memory_order_relaxed);
            return index == tail.load(std::memory_order_acquire) ? nullptr : &entries[index % Capacity];
        }
        void pop() noexcept { head.fetch_add(1, std::memory_order_release); }
    } clock;
    // The high half is the queue epoch and the low half counts stops.
    // Publishing both in one word prevents a concurrent invalidation from
    // acknowledging a stop that has not yet invalidated the queue.
    static constexpr std::uint64_t clock_change = std::uint64_t{1} << 32;
    std::atomic<std::uint64_t> clock_epoch{}, clock_ack{};
    std::atomic<std::int64_t> clock_last_tick{-1};
    std::atomic<std::int64_t> clock_adjustment{};
    std::uint64_t clock_observed{}, stop_observed{};
    std::atomic<bool> clock_running{}; // Sender writes; producer reads after the epoch acknowledgement.
    std::unique_ptr<Queue[]> scheduled{new Queue[routes]{}};
    std::atomic<std::uint64_t> generation{};
    std::uint64_t active{};
    struct Channel {
        bool touched{}, sustain{}, sostenuto{}, bent{};
        std::array<unsigned, 128> held{};
    };
    struct TrackState {
        std::atomic<std::uint64_t> epoch{};
        std::atomic<std::int64_t> adjustment{};
        std::uint64_t observed{};
        std::array<Channel, 16> channels{};
    };
    // Stable routing slots assigned outside the callback. Cancel before reuse.
    std::unique_ptr<TrackState[]> storage{new TrackState[2 * routes]{}};
    std::span<TrackState> tracks{storage.get(), 2 * routes};
    std::atomic<bool> changed{};

    template<class Send>
    void release(TrackState& track, Send& send) {
        auto& channels = track.channels;
        for (unsigned index = 0; index < channels.size(); ++index) {
            auto& channel = channels[index];
            if (!channel.touched) continue;
            const auto controller = static_cast<std::uint8_t>(0xb0 + index);
            // Pedal and bend are channel-wide. Reset a departing owner's
            // values only when that does not lift another owner's pedal.
            bool shared{}, sustain{}, sostenuto{}, bent{};
            for (const auto& other : tracks) if (&other != &track) {
                const auto& state = other.channels[index];
                shared |= state.touched;
                sustain |= state.sustain;
                sostenuto |= state.sostenuto;
                bent |= state.bent;
            }
            if (!shared || (channel.sustain && !sustain)) send(MidiPacket{controller, 64, 0});
            if (!shared || (channel.sostenuto && !sostenuto)) send(MidiPacket{controller, 66, 0});
            for (unsigned key = 0; key < channel.held.size(); ++key) {
                for (auto count = channel.held[key]; count; --count)
                    send(MidiPacket{static_cast<std::uint8_t>(0x80 + index), static_cast<std::uint8_t>(key), 0});
            }
            if (!shared || (channel.bent && !bent))
                send(MidiPacket{static_cast<std::uint8_t>(0xe0 + index), 0, 64});
            channel = {};
        }
    }

public:
    // Producer stops the current batch on false. Cancellation needs no queue slot.
    void cancel() noexcept { generation.fetch_add(1, std::memory_order_release); }
    void cancel(unsigned slot) noexcept {
        if (slot >= tracks.size()) return;
        tracks[slot].epoch.fetch_add(1, std::memory_order_release);
        changed.store(true, std::memory_order_release);
    }
    // Each pending entry records the adjustment in effect when it was queued.
    // Shifting a route changes its deadlines without touching its voice ledger.
    void shift(unsigned slot, std::int64_t amount) noexcept {
        if (slot < routes) tracks[slot].adjustment.fetch_add(amount, std::memory_order_relaxed);
    }
    bool enqueue(MidiPacket packet, std::optional<std::int64_t> due = {}, unsigned slot = 0) noexcept {
        if (slot >= tracks.size() || (due && slot >= routes)) return false;
        if ((due ? scheduled[slot] : live).push({generation.load(), tracks[slot].epoch.load(), tracks[slot].adjustment.load(), slot, due.value_or(0), packet})) return true;
        cancel(slot);
        return false;
    }

    void cancel_clock() noexcept { clock_epoch.fetch_add(clock_change + 1, std::memory_order_acq_rel); }
    std::uint64_t invalidate_clock() noexcept {
        return clock_epoch.fetch_add(clock_change, std::memory_order_acq_rel) + clock_change;
    }
    bool clock_invalidated(std::uint64_t epoch) const noexcept { return clock_ack.load(std::memory_order_acquire) >= epoch; }
    std::int64_t last_clock_tick() const noexcept { return clock_last_tick.load(std::memory_order_acquire); }
    bool clock_is_running() const noexcept { return clock_running.load(std::memory_order_acquire); }
    void shift_clock(std::int64_t amount) noexcept { clock_adjustment.fetch_add(amount, std::memory_order_relaxed); }
    std::uint64_t clock_generation() const noexcept { return clock_epoch.load(std::memory_order_acquire); }
    bool enqueue_clock(MidiPacket packet, std::int64_t due, std::int64_t tick, std::uint64_t epoch) noexcept {
        if (epoch != clock_generation()) return true;
        if (clock.push({epoch, clock_adjustment.load(), due, tick, packet})) return true;
        if (epoch != clock_generation()) return true;
        cancel_clock();
        return false;
    }
    bool enqueue_clock(MidiPacket packet, std::int64_t due, std::int64_t tick = -1) noexcept {
        return enqueue_clock(packet, due, tick, clock_generation());
    }

    // Consumer-thread deadline, useful to wait without polling a busy port.
    std::optional<std::int64_t> next_clock_deadline() const noexcept {
        if (const auto* item = clock.peek())
            return item->due + clock_adjustment.load(std::memory_order_relaxed) - item->adjustment;
        return {};
    }

    // Recheck the clock and cancellation between driver calls.
    template<class Send>
    bool dispatch(std::int64_t now, Send&& send) {
        const auto clock_current = clock_epoch.load(std::memory_order_acquire);
        if (clock_observed != clock_current) {
            const auto stop = clock_current & 0xffffffffu;
            if (stop_observed != stop) {
                if (clock_running) send(MidiPacket{0xfc, 0, 0});
                clock_running = false;
                clock_last_tick.store(-1, std::memory_order_release);
                stop_observed = stop;
            }
            clock_observed = clock_current;
            clock_ack.store(clock_current, std::memory_order_release);
            return true;
        }
        if (const auto* pulse = clock.peek()) {
            if (pulse->epoch != clock_current) { clock.pop(); return true; }
            if (pulse->due + clock_adjustment.load() - pulse->adjustment <= now) {
                const auto packet = pulse->packet;
                const auto tick = pulse->tick;
                clock.pop();
                if (clock_epoch.load(std::memory_order_acquire) != clock_current) return true;
                if (packet.status != 0xfc || clock_running) {
                    send(packet);
                    if (packet.status == 0xfa || packet.status == 0xfb) clock_running = true;
                    if (packet.status == 0xfc) { clock_running = false; clock_last_tick.store(-1, std::memory_order_release); }
                    if (packet.status == 0xf8) clock_last_tick.store(tick, std::memory_order_release);
                }
                return true;
            }
        }
        const auto current = generation.load(std::memory_order_acquire);
        if (active != current || changed.exchange(false, std::memory_order_acquire)) {
            for (auto& track : tracks) {
                const auto epoch = track.epoch.load(std::memory_order_acquire);
                if (active != current || epoch != track.observed) release(track, send);
                track.observed = epoch;
            }
            active = current;
            return true;
        }
        auto* candidate = &live;
        if (!live.peek()) {
            for (std::size_t i = 0; i < routes; ++i) {
                const auto* pending = scheduled[i].peek();
                if (!pending) continue;
                if (pending->generation != active || pending->epoch != tracks[i].observed) {
                    candidate = &scheduled[i];
                    break;
                }
                if (!candidate->peek() || pending->due + tracks[i].adjustment.load() - pending->adjustment <
                    candidate->peek()->due + tracks[candidate->peek()->slot].adjustment.load() - candidate->peek()->adjustment)
                    candidate = &scheduled[i];
            }
        }
        auto& queue = *candidate;
        const auto* entry = queue.peek();
        if (!entry) return false;
        if (entry->generation != active) {
            if (generation.load() == active) queue.pop();
            return true;
        }
        auto& track = tracks[entry->slot];
        if (entry->epoch != track.epoch.load()) {
            queue.pop();
            return true;
        }
        if (entry->epoch != track.observed) return true;
        if (entry->due && entry->due + track.adjustment.load() - entry->adjustment > now) return false;
        const auto packet = entry->packet;
        queue.pop();
        if (!packet.status) { release(track, send); return true; } // Timed loop boundary.
        auto& channel = track.channels[packet.status & 15u];
        const auto kind = packet.status >> 4;
        if (kind < 8 || kind > 14 || packet.first > 127 || packet.second > 127) return true;
        auto& held = channel.held[packet.first];
        const bool off = kind == 8 || (kind == 9 && !packet.second);
        if (off && !held) return true;
        send(packet);
        channel.touched = true;
        if (off) --held;
        else if (kind == 9) ++held;
        else if (kind == 11 && packet.first == 64) channel.sustain = packet.second >= 64;
        else if (kind == 11 && packet.first == 66) channel.sostenuto = packet.second >= 64;
        else if (kind == 14) channel.bent = packet.first != 0 || packet.second != 64;
        return true;
    }
};

// Wait on the sender thread only. The Windows implementation uses a
// high-resolution waitable timer when the operating system supports it.
void midi_sender_wait() noexcept;

// Construct and retire off the audio thread. The callable owns the port and
// must remain usable until the worker has flushed the ledger.
template<class Send>
class MidiSender {
    MidiOutbox<> outbox;
    std::jthread worker;
public:
    explicit MidiSender(Send send)
        : worker([this, sink = std::move(send)](std::stop_token stop) mutable {
            using namespace std::chrono;
            auto now = [] { return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count(); };
            while (!stop.stop_requested()) {
                if (!outbox.dispatch(now(), sink)) midi_sender_wait();
            }
            outbox.cancel_clock();
            outbox.cancel();
            while (outbox.dispatch(now(), sink)) {}
        }) {}
    MidiOutbox<>& producer() noexcept { return outbox; }
};
}
