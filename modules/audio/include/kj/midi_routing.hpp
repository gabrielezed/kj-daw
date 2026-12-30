#pragma once

#include <kj/midi_clock.hpp>
#include <map>

namespace kj {

// Prepare on the owner thread. Reuse unchanged routes so edits elsewhere
// cannot invalidate their queues. The audio thread owns each cursor.
class MidiRouting {
    using Handle = std::shared_ptr<MidiOutbox<>>;
    struct Route {
        TrackId id;
        Handle endpoint;
        MidiOutputTarget dest;
        MidiSchedule cursor;
        std::uint64_t publication{};
        bool recall{true};
        std::atomic<bool> withdrawn{};
        Route(TrackId track, Handle owner, MidiOutputTarget target) : id(track), endpoint(std::move(owner)), dest(target) {}
        void withdraw() noexcept {
            withdrawn.store(true);
            dest.port->cancel(dest.slot);
            dest.port->cancel(MidiOutbox<>::live_slot(dest.slot));
        }
        void cancel() noexcept {
            dest.port->cancel(dest.slot);
            dest.port->cancel(MidiOutbox<>::live_slot(dest.slot));
            cursor.reset();
        }
    };
    struct ClockRoute {
        Handle endpoint;
        int offset{};
        MidiClockSchedule cursor;
        std::uint64_t tempo_signature{}, publication{}, compensation{}, retired{};
        unsigned latency{};
        bool have_tempo{};
        std::atomic<bool> withdrawn{};
        ClockRoute(Handle port, int ms) : endpoint(std::move(port)), offset(ms) {}
        void withdraw() noexcept { withdrawn.store(true); endpoint->cancel_clock(); }
    };
public:
    struct Table : std::vector<std::shared_ptr<Route>> {
        std::vector<std::shared_ptr<ClockRoute>> clocks;
        bool operator==(const Table& other) const {
            return static_cast<const std::vector<std::shared_ptr<Route>>&>(*this) == other && clocks == other.clocks;
        }
    };

    struct Connection { Handle port; int offset_ms; bool clock{}; };
    using Connections = std::map<std::string, Connection>;
    std::atomic<bool> conflict{}, full{}, overload{}, clock_position_out_of_range{};
private:
    Table* current{};
    MidiPresentationTime time;
    std::int64_t pending_clock_shift{}; // Audio thread only.
    std::atomic<bool> reset{}, clock_reset{};
    std::atomic<std::uint64_t> retired_through{};
    bool was_playing{}, conflicting{};

public:
    std::unique_ptr<Table> prepare(const Project& project, const Connections& ports,
                                   const Table* old, bool replacing = false) {
        auto next = std::make_unique<Table>();
        bool clash{};
        std::map<std::pair<std::string, unsigned>, MidiOutputRoute> patches;
        const auto audible = track_audibility(project);
        using Slots = std::array<bool, MidiOutbox<>::routes>;
        std::map<MidiOutbox<>*, Slots> reserved;
        std::map<TrackId, std::shared_ptr<Route>> previous;
        if (old) for (const auto& prior : *old) previous.emplace(prior->id, prior);
        // Reserve surviving identities first. A full endpoint still has
        // room to change offset or replace a route in the same publication.
        for (std::size_t i = 0; i < project.tracks.size(); ++i) {
            const auto& track = project.tracks[i];
            const auto prior = previous.find(track.id);
            const auto port = ports.find(track.midi_output.device);
            if (prior != previous.end() && port != ports.end() && !audible[i].muted && !audible[i].soloed_out &&
                prior->second->endpoint == port->second.port)
                reserved[port->second.port.get()][prior->second->dest.slot] = true;
        }
        for (std::size_t i = 0; i < project.tracks.size(); ++i) {
            const auto& track = project.tracks[i];
            const auto& route = track.midi_output;
            if (route.device.empty() || audible[i].muted || audible[i].soloed_out) continue;
            auto [entry, added] = patches.try_emplace(std::pair{route.device, route.channel}, route);
            if (!added) {
                auto check = [&](unsigned& prior, unsigned value) {
                    if (prior == 128) prior = value;
                    else if (value != 128 && prior != value) clash = true;
                };
                check(entry->second.msb, route.msb);
                check(entry->second.lsb, route.lsb);
                check(entry->second.program, route.program);
            }
            if (!ports.contains(route.device)) continue;
            const auto& connection = ports.at(route.device);
            const auto& endpoint = connection.port;
            const auto offset = connection.offset_ms;
            MidiOutputTarget dest{endpoint.get(), 0, route.channel, route.msb, route.lsb, route.program, offset};
            const auto prior = previous.find(track.id);
            std::shared_ptr<Route> kept;
            if (prior != previous.end() && prior->second->endpoint == endpoint) {
                dest.slot = prior->second->dest.slot;
                if (!replacing && prior->second->dest == dest) kept = prior->second;
            } else {
                auto& used = reserved[endpoint.get()];
                const auto free = std::ranges::find(used, false);
                if (free == used.end()) { full.store(true); continue; }
                dest.slot = static_cast<unsigned>(free - used.begin());
                *free = true;
            }
            if (!kept) kept = std::make_shared<Route>(track.id, endpoint, dest);
            next->push_back(std::move(kept));
        }
        for (const auto& [id, connection] : ports) {
            (void)id;
            if (!connection.clock) continue;
            std::shared_ptr<ClockRoute> kept;
            if (old) for (const auto& prior : old->clocks)
                if (!prior->withdrawn.load() && prior->endpoint == connection.port && prior->offset == connection.offset_ms) kept = prior;
            if (!kept) kept = std::make_shared<ClockRoute>(connection.port, connection.offset_ms);
            next->clocks.push_back(std::move(kept));
        }
        if (old) for (const auto& prior : old->clocks)
            if (std::ranges::find(next->clocks, prior) == next->clocks.end()) prior->withdraw();
        if (clash && !conflicting) conflict.store(true);
        conflicting = clash;
        if (old) for (const auto& prior : *old)
            if (std::ranges::find(*next, prior) == next->end()) prior->withdraw();
        return next;
    }
    // Called by the owner as soon as a port's local clock choice changes.
    void withdraw_clock(Table* table, MidiOutbox<>* port) noexcept {
        if (table) for (const auto& clock : table->clocks)
            if (clock->endpoint.get() == port) clock->withdraw();
    }
    void stop_clocks(Table* table) noexcept {
        if (table) for (const auto& clock : table->clocks) clock->withdraw();
    }
    void cancel() noexcept { reset.store(true); clock_reset.store(true); }
    // A replaced schedule at an unchanged transport position releases notes
    // only. The clock carries its pulses into the new schedule.
    void cancel_notes() noexcept { reset.store(true); }

    // ADR-122 can keep rendering an older version while the replacement
    // catches up. Never send that version through the replacement's routes.
    void change_song(std::uint64_t last_serial) noexcept {
        retired_through.store(last_serial);
        reset.store(true);
    }
    void begin(Table* table, std::uint64_t now, unsigned count, unsigned rate, bool playing, bool ended = false) noexcept {
        current = table;
        const bool jump = rate && time.observe(now, count, rate);
        const bool clear = reset.exchange(false) || (was_playing && !playing && !ended);
        const bool reset_clock = clock_reset.exchange(false) || (was_playing && !playing && !ended);
        const bool ending = was_playing && ended;
        was_playing = playing;
        if (jump) pending_clock_shift += time.adjustment();
        if (!current) {
            if (clear) reset.store(true);
            if (reset_clock || ending) clock_reset.store(true);
        }
        if (current) {
            for (auto& clock : current->clocks) {
                if (!reset_clock && pending_clock_shift) clock->endpoint->shift_clock(pending_clock_shift);
                if (reset_clock || ending) {
                    // An edit can end the song before the pulses reached its end.
                    if (reset_clock || !clock->cursor.ended()) clock->endpoint->cancel_clock();
                    clock->cursor.reset();
                }
            }
            pending_clock_shift = 0;
        }
        if (current) for (auto& route : *current) {
            if (jump && !clear) route->dest.port->shift(route->dest.slot, time.adjustment());
            if (clear) route->cancel();
            else if (ending) {
                // Leave the final timed release in the queue until it reaches the speakers.
                route->cursor.reset();
                route->dest.port->cancel(MidiOutbox<>::live_slot(route->dest.slot));
            }
            if (route->recall && !playing) route->recall = !route->dest.patch();
        }
    }
    void finish() noexcept {
        if (current) for (const auto& route : *current)
            if (route->withdrawn.load()) route->cancel();
        if (current) for (const auto& clock : current->clocks)
            if (clock->withdrawn.load()) { clock->endpoint->cancel_clock(); clock->cursor.reset(); }
        current = nullptr;
    }
    void live(TrackId id, ProcessorEvent event) noexcept {
        if (current) for (auto& route : *current) if (route->id == id) {
            const auto& dest = route->dest;
            if (!dest.port->enqueue(output_message(dest.channel, event), {}, MidiOutbox<>::live_slot(dest.slot)))
                overload.store(true);
        }
    }
    void render(const PlaybackPlan& plan, std::uint64_t frame, std::size_t count, std::size_t offset,
                std::uint64_t delay, unsigned latency, std::uint64_t end, bool restart, std::uint64_t loop_length,
                std::uint64_t serial, MidiClockLoop clock_loop = MidiClockLoop::none,
                std::uint64_t loop_start = 0) noexcept {
        if (serial <= retired_through.load()) return;
        if (current) for (auto& clock : current->clocks) {
            const auto retired = retired_through.load();
            if (clock->have_tempo && (clock->tempo_signature != plan.clock_tempo_signature ||
                                      restart || clock->publication != serial || clock->compensation != delay || clock->latency != latency))
                clock->cursor.retime(*clock->endpoint,
                                     clock->tempo_signature == plan.clock_tempo_signature && clock->retired == retired);
            clock->retired = retired;
            clock->tempo_signature = plan.clock_tempo_signature;
            clock->publication = serial;
            clock->compensation = delay;
            clock->latency = latency;
            clock->have_tempo = true;
            bool out_of_range{};
            if (!clock->cursor.block(*clock->endpoint, plan.timing, time, plan.rate, clock->offset,
                                     frame, count, offset, delay, latency, loop_start, end,
                                     clock_loop, false, out_of_range, &clock->withdrawn)) {
                overload.store(true);
                clock->cursor.reset();
            }
            if (out_of_range) clock_position_out_of_range.store(true);
        }
        if (current) for (auto& route : *current) {
            const auto part = std::ranges::find(plan.external, route->id, &PlaybackPlan::ExternalPart::id);
            if (part == plan.external.end()) {
                if (route->cursor.active()) route->cancel();
                if (route->recall || restart) route->recall = !route->dest.patch();
                continue;
            }
            route->recall = false;
            const bool replaced = std::exchange(route->publication, serial) != serial;
            if (!route->cursor.block(route->dest, *part, time, plan.rate, frame, count, offset, delay,
                                     latency, end, restart, loop_length, replaced)) {
                overload.store(true);
                route->cursor.reset();
            }
        }
    }
};
}
