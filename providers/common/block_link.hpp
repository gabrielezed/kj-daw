#pragma once

#include "isolation.hpp"

namespace kj::hosting {

// One consumer owns the link. Start, restart and retirement require quiescence.
// Each successful start binds a fresh mapping and a fresh pair of events.
enum class Phase { starting, running, faulted, hung, restarting };
enum class Reason { none, exited, protocol, deadline, io };
enum class Signal { ready, pending, late, exited, failed };
enum class Wait { poll, live, offline };
struct Health {
    Phase phase{Phase::starting};
    Reason reason{};
    U64 faults{}, underruns{};
};

// An unresponsive child must leave time for later tracks. Keep the original
// callback deadline as the identity of all splits, even when a wait ends early.
inline auto wait_limit(std::chrono::steady_clock::time_point now,
                       std::chrono::steady_clock::time_point deadline) noexcept {
    return deadline <= now ? deadline : now + (deadline - now) / 2;
}

// A child that loses the CPU briefly, or a plug-in that loads data in process(), recovers
// by itself. Latch hung only after repeated misses span this much callback time. An
// outstanding request is only polled, so the outage costs later tracks no waiting.
inline constexpr std::chrono::milliseconds hang_after{500};

class BlockLink {
public:
    Health status() const noexcept { return health; }
    bool timing_changed() const noexcept { return changed; }

    bool activate(const Start& start, const Ready& ready) noexcept {
        if (health.phase != Phase::starting && health.phase != Phase::restarting) return false;
        if (!valid(start) || !valid(ready, start)) return fail(Reason::protocol);
        health.phase = Phase::running;
        health.reason = Reason::none;
        offline = start.offline != 0;
        instrument = start.instrument != 0;
        block = start.block;
        missed = 0;
        skipped = {};
        sequence = 2;
        outstanding = changed = false;
        reset_pending = true;
        return true;
    }

    bool restart() noexcept {
        if (offline || (health.phase != Phase::hung && health.phase != Phase::faulted)) return false;
        health.phase = Phase::restarting;
        return true;
    }
    // A quiescent control exchange shares the sequence space with audio requests.
    U64 control_sequence() noexcept {
        if (health.phase != Phase::running || outstanding || sequence == UINT64_MAX) return 0;
        return sequence++;
    }
    void reset() noexcept { reset_pending = true; }

    bool fail(Reason reason) noexcept {
        if (health.phase != Phase::faulted && health.phase != Phase::hung) {
            increment(health.faults);
            health.phase = reason == Reason::deadline ? Phase::hung : Phase::faulted;
            health.reason = reason;
        }
        return false;
    }

    // Port::send copies synchronously. Port::read snapshots a reply, observes exit
    // or returns pending at its deadline. Never recycle storage on timeout.
    // False means silence for live output and a fatal error for offline output.
    template<class Port>
    bool process(Port& port, ProcessorContext context, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right, bool exhausted = false) noexcept {
        static_assert(noexcept(port.send(request)) && noexcept(port.read(result, Wait::poll)));
        if (health.phase != Phase::running || changed) return silence(left, right);
        // A split never gets a second wait or counts as a second miss. Starvation
        // by an upstream stage is not evidence that this child is hung.
        if (!offline && context.deadline != std::chrono::steady_clock::time_point{}) {
            if (context.deadline == skipped) return silence(left, right);
            if (exhausted) {
                skipped = context.deadline;
                increment(health.underruns);
                reset_pending = true;
                return silence(left, right);
            }
        }
        active_deadline = context.deadline;
        if (outstanding && !finish(port.read(result, Wait::poll))) return silence(left, right);
        if (changed) return silence(left, right);

        if (left.size() != right.size() || left.empty() || left.size() > block || events.size() > event_limit ||
            context.parameters.size() > parameter_point_limit) {
            fail(Reason::protocol);
            return silence(left, right);
        }
        request.head = header<Request>(Kind::process, sequence);
        request.frames = static_cast<U32>(left.size());
        request.frame = context.frame;
        request.tick = context.tick.value;
        request.tempo = context.milli_bpm;
        request.numerator = context.numerator;
        request.denominator = context.denominator;
        request.loop = context.looping;
        request.reset = reset_pending;
        request.count = static_cast<U32>(events.size());
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[i];
            request.events[i] = {e.occurrence, e.offset, e.pitch, e.velocity, (static_cast<U32>(e.kind) << 1) | U32{e.on}};
        }
        request.parameter_count = static_cast<U32>(context.parameters.size());
        for (std::size_t i = 0; i < context.parameters.size(); ++i) request.parameters[i] = context.parameters[i];
        std::ranges::copy(left, request.pcm.left.begin());
        std::ranges::copy(right, request.pcm.right.begin());
        if (!valid(request, sequence, block, instrument)) {
            fail(Reason::protocol);
            return silence(left, right);
        }
        if (!port.send(request)) {
            fail(Reason::io);
            return silence(left, right);
        }
        outstanding = true;
        reset_pending = false;
        if (!finish(port.read(result, offline ? Wait::offline : Wait::live)) || changed) return silence(left, right);
        if (!receive(result, request.head.sequence, left, right)) {
            fail(Reason::protocol);
            return silence(left, right);
        }
        missed = 0;
        return true;
    }

private:
    // Named so an outlined helper stays a kj::hosting symbol in the callback audit.
    static bool silence(std::span<float> left, std::span<float> right) noexcept {
        std::ranges::fill(left, 0.f);
        std::ranges::fill(right, 0.f);
        return false;
    }
    static void increment(U64& count) noexcept {
        if (count != UINT64_MAX) ++count;
    }
    bool miss() noexcept {
        if (offline) return fail(Reason::deadline);
        skipped = active_deadline;
        // Count one outage until valid audio resumes. Consecutive misses still
        // advance the independent hang detector.
        if (!missed) {
            increment(health.underruns);
            outage = active_deadline;
        }
        reset_pending = true;
        if (missed < 3) ++missed;
        // Without a callback clock only the count applies.
        const bool timed = active_deadline != std::chrono::steady_clock::time_point{};
        if (missed == 3 && (!timed || active_deadline - outage >= hang_after)) return fail(Reason::deadline);
        return false;
    }
    bool finish(Signal signal) noexcept {
        switch (signal) {
        case Signal::exited:
            if (!offline && !missed) increment(health.underruns);
            return fail(Reason::exited);
        case Signal::failed: return fail(Reason::io);
        case Signal::pending: return miss();
        case Signal::late:
        case Signal::ready:
            if (!framed(result, Kind::result, sequence) || result.frames != request.frames ||
                result.timing_changed > 1 || sequence == UINT64_MAX) return fail(Reason::protocol);
            ++sequence;
            changed = result.timing_changed != 0;
            outstanding = false;
            return signal == Signal::ready || miss();
        }
        return fail(Reason::protocol);
    }

    std::chrono::steady_clock::time_point active_deadline{}, skipped{}, outage{};
    Health health{};
    Request request{};
    Result result{};
    U64 sequence{};
    U32 block{}, missed{};
    bool offline{}, instrument{}, changed{}, reset_pending{}, outstanding{};
};
} // namespace kj::hosting
