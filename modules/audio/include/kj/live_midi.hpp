#pragma once

#include <kj/devices.hpp>
#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>

namespace kj {

// Channels are 1..16. Never admit system traffic (including clock) or unsupported
// channel messages to the real-time queues.
struct MidiInputEvent {
    std::uint64_t arrival_us;
    unsigned channel;
    ProcessorEvent message;
};

inline std::optional<MidiInputEvent> parse_midi_input(std::span<const std::uint8_t> bytes,
                                                     std::uint64_t arrival_us) noexcept {
    if (bytes.empty()) return {};
    const auto status = bytes.front() & 0xf0u;
    if (bytes.size() != (status == 0xd0 ? 2u : 3u)) return {};
    if (bytes[1] >= 128 || (bytes.size() == 3 && bytes[2] >= 128)) return {};
    ProcessorEvent event{};
    switch (status) {
    case 0x80:
    case 0x90:
        event.pitch = bytes[1];
        event.on = status == 0x90 && bytes[2] != 0;
        event.velocity = event.on ? bytes[2] : 0;
        break;
    case 0xb0:
        if (bytes[1] > 121 && bytes[1] != 123) return {};
        event.kind = ProcessorEventKind::controller;
        event.pitch = bytes[1];
        event.velocity = bytes[2];
        break;
    case 0xd0:
        event.kind = ProcessorEventKind::pressure;
        event.velocity = bytes[1];
        break;
    case 0xe0:
        event.kind = ProcessorEventKind::pitch_bend;
        event.velocity = bytes[1] | (static_cast<unsigned>(bytes[2]) << 7);
        break;
    default: return {};
    }
    return MidiInputEvent{arrival_us, (bytes.front() & 15u) + 1, event};
}

// Map arrival to one buffer after capture. Both timestamps use the same
// monotonic clock. A future event stays at the queue head until the next block.
inline unsigned midi_offset(std::uint64_t arrival_us, std::uint64_t block_us,
                            unsigned rate, unsigned frames) noexcept {
    if (arrival_us >= block_us || !rate) return frames;
    const auto elapsed = block_us - arrival_us;
    if (elapsed > (std::uint64_t{frames} * 1'000'000) / rate) return 0;
    const auto age = (elapsed * rate + 500'000) / 1'000'000;
    return frames - static_cast<unsigned>(age);
}

// One instance per input, including a separate instance for typing. The
// producer never writes the consumer index. A reset invalidates even a write
// already in flight. The owner must stop the producer before reusing its slot.
template<unsigned Capacity = 256>
class MidiInputQueue {
    static_assert(Capacity && (Capacity & (Capacity - 1)) == 0);
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    struct Entry {
        MidiInputEvent event;
        unsigned epoch;
    };
    std::array<Entry, Capacity> entries{};
    std::atomic<unsigned> write{}, read{}, epoch{};
    unsigned observed{};

public:
    // Any thread. The consumer must issue releases before accepting new notes.
    void reset() noexcept { epoch.fetch_add(1, std::memory_order_release); }

    unsigned generation() const noexcept { return epoch.load(std::memory_order_acquire); }

    bool push(MidiInputEvent event) noexcept { return push(event, generation()); }
    bool push(MidiInputEvent event, unsigned captured) noexcept {
        const auto next = write.load(std::memory_order_relaxed);
        if (next - read.load(std::memory_order_acquire) == Capacity) {
            reset();
            return false;
        }
        entries[next % Capacity] = {event, captured};
        write.store(next + 1, std::memory_order_release);
        return true;
    }

    // Audio thread only. Snapshot the producer once so a busy device cannot
    // extend the callback. A rejected event (no room) also forces a panic.
    template<class Release, class Accept>
    void drain(std::uint64_t block_us, unsigned rate, unsigned frames, Release release, Accept accept) noexcept {
        auto cursor = read.load(std::memory_order_relaxed);
        const auto end = write.load(std::memory_order_acquire);
        const auto current = generation();
        if (observed != current) {
            release();
            observed = current;
        }
        unsigned previous{};
        for (; cursor != end; ++cursor) {
            auto entry = entries[cursor % Capacity];
            if (entry.epoch != current) continue;
            auto& offset = entry.event.message.offset;
            offset = midi_offset(entry.event.arrival_us, block_us, rate, frames);
            if (offset >= frames) break;
            if (offset < previous) offset = previous;
            previous = offset;
            if (!accept(entry.event)) {
                release();
                cursor = end;
                break;
            }
        }
        read.store(cursor, std::memory_order_release);
    }
};

// One ledger per source, bound to its destination until release completes.
// Implement the pedal here so releasing it cannot affect another source or
// scheduled notes. Emit to a sink with reserved space for emergency releases.
class LiveKeys {
    struct Voice {
        unsigned channel{}, pitch{};
        std::uint64_t token{};
        bool released{};
    };
    std::array<Voice, 64> voices{};
    std::array<bool, 16> pedal{};

    template<class Emit>
    void end(unsigned channel, unsigned offset, bool deferred_only, Emit emit) noexcept {
        for (auto& voice : voices) {
            if (voice.channel != channel || (deferred_only && !voice.released)) continue;
            emit(ProcessorEvent{offset, voice.pitch, 0, voice.token, false});
            voice = {};
        }
    }

    template<class Emit>
    static void neutral(unsigned offset, Emit emit) noexcept {
        emit(ProcessorEvent{offset, 64, 0, 0, false, ProcessorEventKind::controller});
        emit(ProcessorEvent{offset, 1, 0, 0, false, ProcessorEventKind::controller});
        emit(ProcessorEvent{offset, 0, 8192, 0, false, ProcessorEventKind::pitch_bend});
        emit(ProcessorEvent{offset, 0, 0, 0, false, ProcessorEventKind::pressure});
    }

public:
    template<class Emit>
    void release(unsigned offset, Emit emit) noexcept {
        for (auto& voice : voices) {
            if (voice.channel) emit(ProcessorEvent{offset, voice.pitch, 0, voice.token, false});
            voice = {};
        }
        pedal.fill(false);
        neutral(offset, emit);
    }

    // Share the token counter across sources. False requests an emergency
    // release, as for queue exhaustion.
    template<class Emit>
    bool apply(MidiInputEvent input, std::uint64_t& tokens, Emit emit) noexcept {
        const auto channel = input.channel;
        if (!channel || channel > pedal.size()) return false;
        auto event = input.message;
        auto& down = pedal[channel - 1];
        if (event.kind == ProcessorEventKind::controller) {
            if (event.pitch == 64) {
                down = event.velocity >= 64;
                if (!down) end(channel, event.offset, true, emit);
                return true;
            }
            if (event.pitch == 120 || event.pitch == 121 || event.pitch == 123) {
                down = false;
                end(channel, event.offset, event.pitch == 121, emit);
                neutral(event.offset, emit);
                return true;
            }
        }
        if (event.kind == ProcessorEventKind::note) {
            if (event.on) {
                auto slot = std::ranges::find(voices, 0u, &Voice::channel);
                if (slot == voices.end()) return false;
                event.occurrence = ++tokens;
                *slot = {channel, event.pitch, event.occurrence, false};
            } else {
                Voice* oldest{};
                for (auto& voice : voices)
                    if (voice.channel == channel && voice.pitch == event.pitch && !voice.released &&
                        (!oldest || voice.token < oldest->token)) oldest = &voice;
                if (!oldest) return true;
                if (down) {
                    oldest->released = true;
                    return true;
                }
                event.occurrence = oldest->token;
                *oldest = {};
            }
        }
        emit(event);
        return true;
    }
};
}
