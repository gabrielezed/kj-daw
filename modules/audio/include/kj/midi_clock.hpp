#pragma once

#include <kj/midi_schedule.hpp>

namespace kj {

enum class MidiClockLoop { none, pattern, recording };

// The cursor is an arrangement frame while ahead measures elapsed device
// frames, including a possible wrap. No rounded pulse interval is accumulated.
class MidiClockSchedule {
    std::uint64_t next{}, ahead{}, expected{};
    bool active{}, joining{};
    std::int64_t first_tick{}, minimum_tick{-1}, short_tick{}, short_first{}, short_base{}, short_present_base{};
    std::uint64_t invalidation{};
    bool keep_continuity{}, present_seam{};

    static std::int64_t first_at(const TempoIndex& timing, std::uint64_t frame, std::int64_t step) noexcept {
        auto tick = timing.tick({frame}).value;
        if (timing.frame({tick}).value < frame) ++tick;
        return ((tick + step - 1) / step) * step;
    }
public:
    void reset() noexcept { active = false; invalidation = 0; minimum_tick = -1; }
    void retime(MidiOutbox<>& port, bool preserve) noexcept {
        if (active && !invalidation) {
            invalidation = port.invalidate_clock();
            keep_continuity = preserve;
        } else if (invalidation) keep_continuity &= preserve;
    }
    bool block(MidiOutbox<>& port, const TempoIndex& timing, const MidiPresentationTime& time,
               unsigned rate, int offset_ms, std::uint64_t frame, std::size_t count,
               std::size_t offset, std::uint64_t compensation, unsigned latency,
               std::uint64_t loop_start, std::uint64_t end, MidiClockLoop loop,
               bool restart, bool& out_of_range, const std::atomic<bool>* withdrawn = nullptr) noexcept {
        const bool short_recording = loop == MidiClockLoop::recording &&
            timing.frame({first_at(timing, loop_start, 240)}).value >= end;
        const auto start_tick = short_recording ? timing.tick({loop_start}).value : 0;
        const auto end_tick = short_recording ? timing.tick({end}).value : 0;
        if (active && short_recording && present_seam && frame == loop_start) {
            short_present_base += end_tick - start_tick;
            present_seam = false;
        }
        if (short_recording) present_seam = frame + count == end;
        if (invalidation) {
            if (!port.clock_invalidated(invalidation)) return true;
            invalidation = 0;
            const auto sent = port.last_clock_tick();
            if (short_recording) {
                next = frame;
                ahead = 0;
                active = true;
                joining = false;
                minimum_tick = -1;
                short_base = short_present_base;
                short_tick = (sent < 0 ? short_first : sent + 40) - short_base;
            } else {
                auto following = sent < 0 ? first_tick : sent + 40;
                if (sent >= 0 && loop != MidiClockLoop::none && timing.frame({following}).value >= end &&
                    frame < timing.frame({sent}).value)
                    following = first_at(timing, loop_start, 40);
                const auto current = first_at(timing, frame, 40);
                if ((sent >= 0 && (current <= following || keep_continuity)) ||
                    (sent < 0 && port.clock_is_running())) {
                    next = frame;
                    ahead = 0;
                    minimum_tick = following;
                    active = true;
                    joining = false;
                } else {
                    active = false;
                }
            }
        }
        if (active && !restart && expected != frame) {
            // Audio compensation can restart a graph behind the already
            // published clock horizon. Do not duplicate those pulses.
            if (next >= frame) ahead = next - frame;
            else if (loop != MidiClockLoop::none && end > loop_start)
                ahead = end - frame + next - loop_start;
            else { next = frame; ahead = 0; }
        }
        if (!active || restart) {
            port.cancel_clock();
            next = frame;
            ahead = 0;
            active = true;
            joining = true;
            first_tick = first_at(timing, frame, 240);
            if (short_recording) {
                joining = false;
                short_tick = first_at(timing, frame, 40);
                short_first = short_tick;
                short_base = short_present_base = 0;
                if (first_tick > 16383 * 240) out_of_range = true;
            }
            minimum_tick = -1;
        }
        expected = frame + count;
        if (loop != MidiClockLoop::none && expected == end) expected = loop_start;
        const auto advance = midi_read_ahead(rate, offset_ms, compensation, latency);
        const auto due = [&](std::uint64_t distance) {
            return time.deadline(static_cast<std::int64_t>(distance + offset),
                                 static_cast<unsigned>(compensation), latency, offset_ms);
        };
        // Capture the epoch before checking withdrawal. A concurrent port
        // removal then makes every entry of this block stale.
        const auto epoch = port.clock_generation();
        if (withdrawn && withdrawn->load()) return true;
        const auto push = [&](MidiPacket p, std::int64_t when) { return port.enqueue_clock(p, when, -1, epoch); };
        // A running sender can acknowledge a plan replacement after the
        // processing cursor has advanced. Preserve each missed grid index.
        while (minimum_tick >= 0 && timing.frame({minimum_tick}).value < next) {
            const auto before = next - timing.frame({minimum_tick}).value;
            const auto relative = static_cast<std::int64_t>(ahead + offset) - static_cast<std::int64_t>(before);
            const auto when = time.deadline(relative, static_cast<unsigned>(compensation), latency, offset_ms);
            if (!port.enqueue_clock({0xf8, 0, 0}, when, minimum_tick, epoch)) return false;
            minimum_tick += 40;
        }
        if (short_recording && minimum_tick >= 0) short_tick = minimum_tick;
        while (short_recording && (short_tick < start_tick ||
               (short_tick < end_tick && timing.frame({short_tick}).value < next))) {
            if (!port.enqueue_clock({0xf8, 0, 0}, due(0), short_base + short_tick, epoch)) return false;
            short_tick += 40;
        }
        while (ahead < count + advance && next < end) {
            const auto length = std::min(end - next, count + advance - ahead);
            auto pulse_tick = short_recording ? short_tick : first_at(timing, next, 40);
            if (joining && first_tick <= 16383 * 240) pulse_tick = std::max(pulse_tick, first_tick);
            if (minimum_tick >= 0) pulse_tick = std::max(pulse_tick, minimum_tick);
            while (true) {
                const auto at = timing.frame({pulse_tick}).value;
                if (at >= next + length) break;
                const auto when = due(ahead + at - next);
                if (joining) {
                    if (first_tick == 0) {
                        if (!push({0xfa, 0, 0}, when - 1000)) return false;
                    } else if (first_tick <= 16383 * 240) {
                        const auto position = static_cast<unsigned>(first_tick / 240);
                        if (!push({0xf2, static_cast<std::uint8_t>(position & 127), static_cast<std::uint8_t>(position >> 7)}, when - 1000) ||
                            !push({0xfb, 0, 0}, when - 1000)) return false;
                    } else out_of_range = true;
                    joining = false;
                }
                if (!port.enqueue_clock({0xf8, 0, 0}, when, short_recording ? short_base + pulse_tick : pulse_tick, epoch)) return false;
                minimum_tick = -1;
                pulse_tick += 40;
            }
            if (short_recording) short_tick = pulse_tick;
            ahead += length;
            next += length;
            if (next == end) {
                if (loop == MidiClockLoop::none) {
                    if (!push({0xfc, 0, 0}, due(ahead))) return false;
                    break;
                }
                const auto seam_start_tick = timing.tick({loop_start}).value;
                const auto seam_end_tick = timing.tick({end}).value;
                const auto first_sixteenth = first_at(timing, loop_start, 240);
                const bool short_loop = timing.frame({first_sixteenth}).value >= end;
                if (loop == MidiClockLoop::pattern && (seam_end_tick - seam_start_tick) % 240 != 0) {
                    if (!push({0xfc, 0, 0}, due(ahead)) || !push({0xfa, 0, 0}, due(ahead))) return false;
                } else if (loop == MidiClockLoop::recording && !short_loop) {
                    if (!push({0xfc, 0, 0}, due(ahead))) return false;
                    joining = true;
                    first_tick = first_sixteenth;
                }
                if (short_recording) {
                    short_tick -= seam_end_tick - seam_start_tick;
                    short_base += seam_end_tick - seam_start_tick;
                }
                if (minimum_tick >= 0 && timing.frame({minimum_tick}).value >= end)
                    minimum_tick = first_at(timing, loop_start, 40);
                next = loop_start;
            }
        }
        ahead -= std::min<std::uint64_t>(count, ahead);
        return true;
    }
};
}
