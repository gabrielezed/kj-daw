#pragma once

#include "isolation.hpp"

namespace kj::vst3::isolation {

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
                 std::span<float> left, std::span<float> right) noexcept {
        static_assert(noexcept(port.send(request)) && noexcept(port.read(result, Wait::poll)));
        const auto silence = [&] {
            std::ranges::fill(left, 0.f);
            std::ranges::fill(right, 0.f);
            return false;
        };
        if (health.phase != Phase::running || changed) return silence();
        if (outstanding && !finish(port.read(result, Wait::poll))) return silence();
        if (changed) return silence();

        if (left.size() != right.size() || left.empty() || left.size() > block || events.size() > event_limit) {
            fail(Reason::protocol);
            return silence();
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
            request.events[i] = {e.occurrence, e.offset, e.pitch, e.velocity, e.on};
        }
        std::ranges::copy(left, request.pcm.left.begin());
        std::ranges::copy(right, request.pcm.right.begin());
        if (!valid(request, sequence, block, instrument)) {
            fail(Reason::protocol);
            return silence();
        }
        if (!port.send(request)) {
            fail(Reason::io);
            return silence();
        }
        outstanding = true;
        reset_pending = false;
        if (!finish(port.read(result, offline ? Wait::offline : Wait::live)) || changed) return silence();
        if (!receive(result, request.head.sequence, left, right)) {
            fail(Reason::protocol);
            return silence();
        }
        missed = 0;
        return true;
    }

private:
    static void increment(U64& count) noexcept {
        if (count != UINT64_MAX) ++count;
    }
    bool miss() noexcept {
        if (offline) return fail(Reason::deadline);
        increment(health.underruns);
        reset_pending = true;
        if (++missed == 3) return fail(Reason::deadline);
        return false;
    }
    bool finish(Signal signal) noexcept {
        switch (signal) {
        case Signal::exited: return fail(Reason::exited);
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

    Health health{};
    Request request{};
    Result result{};
    U64 sequence{};
    U32 block{}, missed{};
    bool offline{}, instrument{}, changed{}, reset_pending{}, outstanding{};
};
} // namespace kj::vst3::isolation
