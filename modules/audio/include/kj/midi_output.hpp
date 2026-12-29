#pragma once

#include <kj/devices.hpp>
#include <array>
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
    double start{}, next{}, period{};
public:
    void observe(std::uint64_t arrival, unsigned frames, unsigned rate) noexcept {
        period = 1'000'000.0 / rate;
        const double now = static_cast<double>(arrival);
        start = next == 0 ? now : next + (now - next) / 16;
        next = start + frames * period;
    }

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
        return kind == 12 || kind == 13 ? 2u : 3u;
    }
    bool operator==(const MidiPacket&) const = default;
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
template<std::size_t Capacity = 4096>
class MidiOutbox {
    static_assert(Capacity > 0 && std::atomic<std::uint64_t>::is_always_lock_free);
    struct Entry {
        std::uint64_t generation;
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
    } live, scheduled;
    std::atomic<std::uint64_t> generation{};
    std::uint64_t active{};
    struct Channel {
        bool touched{};
        std::array<unsigned, 128> held{};
    };
    std::array<Channel, 16> channels{};

    template<class Send>
    void release(Send& send) {
        for (unsigned index = 0; index < channels.size(); ++index) {
            auto& channel = channels[index];
            if (!channel.touched) continue;
            const auto controller = static_cast<std::uint8_t>(0xb0 + index);
            send(MidiPacket{controller, 64, 0});
            send(MidiPacket{controller, 66, 0});
            for (unsigned key = 0; key < channel.held.size(); ++key) {
                for (auto count = channel.held[key]; count; --count)
                    send(MidiPacket{static_cast<std::uint8_t>(0x80 + index), static_cast<std::uint8_t>(key), 0});
            }
            send(MidiPacket{static_cast<std::uint8_t>(0xe0 + index), 0, 64});
            channel = {};
        }
    }

public:
    // Producer stops the current batch on false. Cancellation needs no queue slot.
    void cancel() noexcept { generation.fetch_add(1, std::memory_order_release); }
    bool enqueue(MidiPacket packet, std::optional<std::int64_t> due = {}) noexcept {
        if ((due ? scheduled : live).push({generation.load(), due.value_or(0), packet})) return true;
        cancel();
        return false;
    }

    // Recheck the clock and cancellation between driver calls.
    template<class Send>
    bool dispatch(std::int64_t now, Send&& send) {
        const auto current = generation.load(std::memory_order_acquire);
        if (active != current) {
            release(send);
            active = current;
            return true;
        }
        auto& queue = live.peek() ? live : scheduled;
        const auto* entry = queue.peek();
        if (!entry) return false;
        if (entry->generation != active) {
            if (generation.load() == active) queue.pop();
            return true;
        }
        if (entry->due > now) return false;
        const auto packet = entry->packet;
        queue.pop();
        auto& channel = channels[packet.status & 15u];
        const auto kind = packet.status >> 4;
        if (kind < 8 || kind > 14 || packet.first > 127 || packet.second > 127) return true;
        auto& held = channel.held[packet.first];
        const bool off = kind == 8 || (kind == 9 && !packet.second);
        if (off && !held) return true;
        send(packet);
        channel.touched = true;
        if (off) --held;
        else if (kind == 9) ++held;
        return true;
    }
};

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
                if (!outbox.dispatch(now(), sink)) std::this_thread::sleep_for(microseconds{250});
            }
            outbox.cancel();
            while (outbox.dispatch(now(), sink)) {}
        }) {}
    MidiOutbox<>& producer() noexcept { return outbox; }
};
}
