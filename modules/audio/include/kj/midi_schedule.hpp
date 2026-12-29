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

// A device offset can require a bounded read ahead of the processing cursor.
inline std::uint64_t midi_read_ahead(unsigned rate, int offset_ms, std::uint64_t compensation,
                                     unsigned latency) noexcept {
    const auto early = static_cast<std::uint64_t>(std::max(0, -offset_ms)) * rate / 1000;
    return early - std::min(early, compensation + latency);
}

// 'next' is an arrangement frame. 'ahead' is elapsed device time in
// frames, so it remains meaningful when next wraps to an earlier frame.
class MidiSchedule {
    std::uint64_t next{}, ahead{}, expected{}, fingerprint{};
    bool playing{}, chase{};
public:
    bool active() const noexcept { return playing; }
    void reset() noexcept { playing = false; }

    bool block(const MidiOutputTarget& dest, const PlaybackPlan::ExternalPart& part,
               const MidiPresentationTime& time, unsigned rate, std::uint64_t frame,
               std::size_t count, std::size_t offset, std::uint64_t compensation,
               unsigned latency, std::uint64_t end, bool restart, std::uint64_t loop_length = 0, bool replaced = false) noexcept {
        const auto& sequence = part.sequence;
        auto& port = *dest.port;
        // A graph rebuild for another track can restart audio at the
        // presented tick. Keep this track's sent keys and read-ahead cursor
        // across the compensation warm-up. Explicit transport changes reset
        // the cursor separately, even if a publication happens concurrently.
        const bool keep = playing && replaced && fingerprint == part.fingerprint && !loop_length;
        if (keep && expected != frame) {
            ahead = next > frame ? next - frame : 0;
            if (next < frame) {
                // A tick can round forward. Do not skip a release in the gap.
                auto pending = std::ranges::lower_bound(sequence.events, next, {}, &ProcessorTrack::Event::frame);
                for (; pending != sequence.events.end() && pending->frame < frame; ++pending)
                    if (!port.enqueue(output_message(dest.channel, pending->message), {}, dest.slot)) return false;
                next = frame;
            }
        }
        if (!keep && (!playing || restart || expected != frame || fingerprint != part.fingerprint)) {
            port.cancel(dest.slot);
            if (!dest.patch()) return false;
            next = frame;
            ahead = 0;
            chase = true;
            fingerprint = part.fingerprint;
            playing = true;
        }
        expected = frame + count;
        if (loop_length && expected == end) expected = end - loop_length;
        const auto advance = midi_read_ahead(rate, dest.offset_ms, compensation, latency);
        const auto due = [&](std::uint64_t distance) {
            return time.deadline(static_cast<std::int64_t>(distance + offset),
                                 static_cast<unsigned>(compensation), latency, dest.offset_ms);
        };
        const auto emit = [&](ProcessorEvent event, std::uint64_t distance) {
            return port.enqueue(output_message(dest.channel, event), due(distance), dest.slot);
        };
        while (ahead < count + advance && next < end) {
            if (chase) {
                for (const auto& lane : sequence.controls) {
                    const auto it = std::ranges::lower_bound(lane.events, next, {}, [&](auto i) {
                        return sequence.events[i].frame;
                    });
                    if (it != lane.events.begin() && !emit(sequence.events[*std::prev(it)].message, ahead)) return false;
                }
                chase = false;
            }
            const auto length = std::min(end - next, count + advance - ahead);
            auto it = std::ranges::lower_bound(sequence.events, next, {}, &ProcessorTrack::Event::frame);
            for (; it != sequence.events.end() && it->frame < next + length; ++it)
                if (!emit(it->message, ahead + it->frame - next)) return false;
            ahead += length;
            next += length;
            if (next == end) {
                if (!port.enqueue({}, due(ahead), dest.slot)) return false;
                next -= loop_length;
                chase = true;
            }
        }
        ahead -= std::min<std::uint64_t>(count, ahead);
        return true;
    }
};
}
