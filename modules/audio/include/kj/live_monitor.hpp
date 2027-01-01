#pragma once

#include <kj/live_midi.hpp>
#include <kj/midi_take.hpp>
#include <kj/playback.hpp>
#include <cmath>

namespace kj {

// Slot zero is the typing keyboard. Each physical port owns one producer.
struct LiveInputs {
    static constexpr unsigned slots = 9;
    std::array<MidiInputQueue<>, slots> queues{};
    std::atomic<bool> overload{}, missing{};
    void* context{};
    void (*forward)(void*, TrackId, ProcessorEvent) noexcept {};
    MidiCapture* capture{}; // Audio thread only, scoped to one playback block.
    void reset() noexcept { for (auto& queue : queues) queue.reset(); }
};

// Adapter boundary for a single physical or simulated port. A change to the
// filter invalidates bytes received under its predecessor, even in flight.
class MidiReceiver {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static constexpr unsigned disconnected = 17;
    std::atomic<unsigned> filter{disconnected};
    std::atomic<std::uint64_t> last{};
public:
    void route(MidiInputQueue<>& queue, const MidiRoute& selected, std::string_view id, bool enabled) noexcept {
        const auto next = enabled && (selected.input.empty() || selected.input == id) ? selected.channel : disconnected;
        if (filter.exchange(next) != next) queue.reset();
    }
    void disconnect(MidiInputQueue<>& queue) noexcept {
        filter.store(disconnected);
        last.store(0);
        queue.reset();
    }
    bool active(std::uint64_t time) const noexcept {
        const auto stamp = last.load();
        return stamp && time >= stamp && time - stamp < 250000;
    }
    bool receive(MidiInputQueue<>& queue, std::span<const std::uint8_t> bytes, std::uint64_t time) noexcept {
        const auto captured = queue.generation();
        const auto message = parse_midi_input(bytes, time);
        if (!message) return true;
        last.store(time);
        const auto channel = filter.load();
        return (channel && channel != message->channel) || queue.push(*message, captured);
    }
};

// Bound to one destination, mutated only by the audio consumer. One block of
// messages is shared by all sources. Reserve room for every possible release.
class LivePerformance {
    std::array<LiveKeys, LiveInputs::slots> keys{};
    std::array<ProcessorEvent, 512> events{};
    std::size_t count{}, sounding{};
    std::uint64_t token{};
    void emit(ProcessorEvent event) noexcept {
        if (event.kind == ProcessorEventKind::note) {
            if (event.on) ++sounding;
            else --sounding;
        }
        auto i = count++;
        while (i && events[i-1].offset > event.offset) {
            events[i] = events[i-1];
            --i;
        }
        events[i] = event;
    }
public:
    bool held() const noexcept { return sounding != 0; }
    std::span<const ProcessorEvent> collect(LiveInputs& inputs, std::uint64_t us, unsigned rate,
                                            unsigned frames, bool closing = false, TrackId destination = {}) noexcept {
        count = 0;
        bool panic = closing;
        const auto forward = [&](ProcessorEvent event) {
            if (inputs.forward && destination.value) inputs.forward(inputs.context, destination, event);
        };
        const auto append = [&](ProcessorEvent event) {
            forward(event);
            if (inputs.capture && !closing) inputs.capture->append(event);
            emit(event);
        };
        // At most 64 voices across ports, four controls per reset, and
        // one incoming message that can itself release all 64 voices.
        constexpr auto reserve = 2 * (64 + 4 * LiveInputs::slots) + 4;
        if (!closing) for (unsigned i = 0; i < keys.size(); ++i) {
            inputs.queues[i].drain(us, rate, frames, [&] {
                if (!panic) {
                    if (inputs.capture) inputs.capture->arrival(us);
                    keys[i].release(0, [&](ProcessorEvent event) {
                        forward(event);
                        if (inputs.capture && event.kind == ProcessorEventKind::note) inputs.capture->append(event);
                        emit(event);
                    });
                }
            }, [&](MidiInputEvent event) {
                if (panic) return false;
                // LiveKeys turns the pedal into longer notes for internal voices.
                // Hardware also needs the pedal itself, in input order.
                if (event.message.kind == ProcessorEventKind::controller && event.message.pitch == 64)
                    forward(event.message);
                if (inputs.capture) {
                    inputs.capture->arrival(event.arrival_us);
                    if (event.message.kind == ProcessorEventKind::controller && event.message.pitch == 64)
                        inputs.capture->append(event.message);
                }
                if (count >= events.size() - reserve ||
                    (sounding >= 64 && event.message.on) || !keys[i].apply(event, token, append)) {
                    panic = true;
                    inputs.overload.store(true);
                    return false;
                }
                return true;
            });
        }
        if (panic) {
            const auto offset = count ? events[count-1].offset : 0;
            for (auto& source : keys) source.release(offset, append);
        }
        return std::span(events).first(count);
    }
};

// The worker owns construction and retirement. A monitor has a continuous
// sample clock independent of edits, seeks and pattern wraps.
class LiveMonitor {
    struct Voice {
        std::uint64_t token{}, age{}, held{};
        unsigned pitch{}, velocity{};
        Modulation::Point point{};
    };
    PreparedInstrument instrument{};
    std::array<Voice, 64> voices{};
    float ratio{1}, volume{1}, expression{1}, bend_range{2};
    std::uint64_t frame{}, remaining{}, tail{};
    LivePerformance performance;
    std::uint16_t channel{};
    std::shared_ptr<ProcessorLane> processor;
    std::vector<ProcessorEvent> event_buffer = std::vector<ProcessorEvent>(MixScratch::event_capacity);
    void play(std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept;
public:
    bool external_only() const noexcept { return !tail; }
    TrackId target() const noexcept { return plan.tracks[channel]; }
    bool held() const noexcept { return performance.held(); }
    PlaybackPlan plan;
    MixPlan mix;
    LiveMonitor(const Project&, TrackId, unsigned, const DeviceCatalog&, ProcessorDomain*, std::stop_token = {});
    void render(LiveInputs&, std::uint64_t, MixScratch&, std::span<float>, std::span<float>, bool closing = false,
                bool dry_only = false) noexcept;
};
}
