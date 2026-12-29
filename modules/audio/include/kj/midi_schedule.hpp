#pragma once

#include <kj/midi_output.hpp>
#include <kj/playback.hpp>

namespace kj {

struct MidiOutputTarget {
    MidiOutbox<>* port{};
    unsigned slot{}, channel{}, msb{}, lsb{}, program{};
    int offset_ms{};
    bool operator==(const MidiOutputTarget&) const = default;

    bool patch() const noexcept {
        const auto cc = static_cast<std::uint8_t>(0xb0u + channel - 1);
        return (msb == 128 || port->enqueue({cc, 0, static_cast<std::uint8_t>(msb)}, {}, slot)) &&
               (lsb == 128 || port->enqueue({cc, 32, static_cast<std::uint8_t>(lsb)}, {}, slot)) &&
               (program == 128 || port->enqueue({static_cast<std::uint8_t>(0xc0u + channel - 1),
                                                 static_cast<std::uint8_t>(program), 0}, {}, slot));
    }
};

// One cursor per stable route. The lookahead advances independently of the
// rendering cursor, without scheduling across a loop seam.
class MidiSchedule {
    std::uint64_t next{}, expected{}, fingerprint{};
    bool playing{};
public:
    bool active() const noexcept { return playing; }
    void reset() noexcept { playing = false; }

    bool block(const MidiOutputTarget& dest, const PlaybackPlan::ExternalPart& part,
               const MidiPresentationTime& time, unsigned rate, std::uint64_t frame,
               std::size_t count, std::size_t offset, std::uint64_t compensation,
               unsigned latency, std::uint64_t end, bool restart) noexcept {
        const auto& sequence = part.sequence;
        const auto due = [&](std::uint64_t at) {
            return time.deadline(static_cast<std::int64_t>(at + offset) - static_cast<std::int64_t>(frame),
                                 static_cast<unsigned>(compensation), latency, dest.offset_ms);
        };
        auto& port = *dest.port;
        const auto emit = [&](ProcessorEvent event, std::uint64_t at) {
            return port.enqueue(output_message(dest.channel, event), due(at), dest.slot);
        };
        const bool start = !playing || restart || fingerprint != part.fingerprint;
        if (start || expected != frame) {
            if (start) {
                port.cancel(dest.slot);
                if (!dest.patch()) return false;
            }
            next = frame;
            for (const auto& lane : sequence.controls) {
                const auto it = std::ranges::lower_bound(lane.events, frame, {}, [&](auto i) {
                    return sequence.events[i].frame;
                });
                if (it != lane.events.begin() && !emit(sequence.events[*std::prev(it)].message, frame)) return false;
            }
            fingerprint = part.fingerprint;
            playing = true;
        }
        expected = frame + count;
        if (next >= end) return true;
        const auto advance = static_cast<std::uint64_t>(std::max(0, -dest.offset_ms)) * rate / 1000;
        const auto limit = std::min(end, expected + advance);
        auto it = std::ranges::lower_bound(sequence.events, next, {}, &ProcessorTrack::Event::frame);
        for (; it != sequence.events.end() && it->frame < limit; ++it)
            if (!emit(it->message, it->frame)) return false;
        next = limit;
        return next != end || port.enqueue({}, due(end), dest.slot);
    }
};
}
