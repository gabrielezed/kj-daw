#pragma once

#include "LiveInput.hpp"
#include <kj/midi_schedule.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_data_structures/juce_data_structures.h>
#include <map>
#include <mutex>

namespace kj::ui {

class MidiOutputs {
public:
    struct Row {
        std::string id, name;
        bool enabled{}, connected{}, opened{}, active{};
        int offset{};
        bool operator==(const Row&) const = default;
    };
    std::vector<Row> rows;
    std::atomic<bool> conflict{}, full{};
private:
    using Clock = std::chrono::steady_clock;
    static std::uint64_t micros() noexcept {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
    }
    struct Echo {
        std::array<std::atomic<std::uint64_t>, 256> recent{};
        std::atomic<unsigned> next{};
        static std::uint64_t key(MidiPacket p) noexcept {
            return (std::uint64_t{p.status} << 16) | (std::uint64_t{p.first} << 8) | p.second;
        }
        void remember(MidiPacket p, std::uint64_t now) noexcept {
            recent[next.fetch_add(1) % recent.size()].store((now << 24) | key(p));
        }
    } echo;
    struct Sink {
        std::unique_ptr<juce::MidiOutput> device;
        Echo* echo;
        std::atomic<std::uint64_t>* last;
        void operator()(MidiPacket packet) {
            const auto time = micros();
            last->store(time);
            echo->remember(packet, time);
            const juce::uint8 bytes[]{packet.status, packet.first, packet.second};
            device->sendMessageNow(juce::MidiMessage(bytes, static_cast<int>(packet.size())));
        }
    };
    struct Endpoint {
        std::atomic<std::uint64_t> last{};
        MidiSender<Sink> sender;
        Endpoint(std::unique_ptr<juce::MidiOutput> device, Echo& history)
            : sender(Sink{std::move(device), &history, &last}) {}
    };
    using Handle = std::shared_ptr<Endpoint>;
    struct Route {
        TrackId id;
        Handle endpoint;
        MidiOutputTarget dest;
        MidiSchedule cursor;
        bool recall{true};
        std::atomic<bool> withdrawn{};
        Route(TrackId track, Handle owner, MidiOutputTarget target) : id(track), endpoint(std::move(owner)), dest(target) {}
        void withdraw() noexcept {
            withdrawn.store(true);
            dest.port->cancel(dest.slot);
        }
        void cancel() noexcept {
            dest.port->cancel(dest.slot);
            cursor.reset();
        }
    };
    using Table = std::vector<std::shared_ptr<Route>>;
    juce::PropertiesFile* preferences{};
    std::mutex lock;
    std::map<std::string, Row> choices;
    std::map<std::string, Handle> available;
    std::vector<Row> inventory;
    std::uint64_t revision{}, seen{};
    std::weak_ptr<const Project> previous;
    std::jthread worker;
    Handover<Table> routes;
    Table* current{};
    MidiPresentationTime time;
    std::atomic<bool> reset{};
    bool was_playing{}, conflicting{}, replacing{};

    void poll(std::stop_token stop) {
        std::map<std::string, Handle> opened;
        std::vector<Handle> retiring;
        while (!stop.stop_requested()) {
            std::map<std::string, Row> list;
            {
                std::scoped_lock guard(lock);
                list = choices;
            }
            for (const auto& device : juce::MidiOutput::getAvailableDevices()) {
                auto& row = list[device.identifier.toStdString()];
                row.id = device.identifier.toStdString();
                row.name = device.name.toStdString();
                row.connected = true;
            }
            for (auto it = opened.begin(); it != opened.end();) {
                const auto found = list.find(it->first);
                if (found != list.end() && found->second.enabled && found->second.connected) { ++it; continue; }
                it->second->sender.producer().cancel();
                retiring.push_back(std::move(it->second));
                it = opened.erase(it);
            }
            std::vector<Row> next;
            for (auto& [id, row] : list) {
                if (row.connected && row.enabled && !opened.contains(id)) {
                    if (auto device = juce::MidiOutput::openDevice(juce::String(id)))
                        opened[id] = std::make_shared<Endpoint>(std::move(device), echo);
                }
                if (const auto it = opened.find(id); it != opened.end()) {
                    row.opened = true;
                    row.active = micros() - it->second->last.load() < 250000;
                }
                next.push_back(row);
            }
            {
                std::scoped_lock guard(lock);
                if (available != opened || inventory != next) ++revision;
                available = opened;
                inventory = std::move(next);
            }
            std::erase_if(retiring, [](const auto& item) { return item.use_count() == 1; });
            std::this_thread::sleep_for(std::chrono::milliseconds(125));
        }
    }
public:
    void start(juce::PropertiesFile* store) {
        preferences = store;
        if (store) if (auto xml = store->getXmlValue("midiOutputs"))
            for (auto* item : xml->getChildIterator()) {
                const auto id = item->getStringAttribute("id").toStdString();
                choices[id] = {id, item->getStringAttribute("name").toStdString(), item->getBoolAttribute("enabled"),
                               false, false, false, std::clamp(item->getIntAttribute("offset"), -250, 250)};
            }
        worker = std::jthread([this](std::stop_token stop) { poll(stop); });
    }
    void configure(const Row& row, bool on, int offset) {
        std::scoped_lock guard(lock);
        choices[row.id] = {row.id, row.name, on, false, false, false, offset};
        juce::XmlElement xml("outputs");
        for (const auto& [id, choice] : choices) {
            auto* item = xml.createNewChildElement("port");
            item->setAttribute("id", juce::String(id));
            item->setAttribute("name", juce::String(choice.name));
            item->setAttribute("enabled", choice.enabled);
            item->setAttribute("offset", choice.offset);
        }
        if (preferences) preferences->setValue("midiOutputs", &xml);
    }
    bool echoed(const juce::MidiMessage& data) const noexcept {
        const auto size = data.getRawDataSize();
        if (size != 2 && size != 3) return false;
        const auto* bytes = data.getRawData();
        const auto key = Echo::key({bytes[0], bytes[1], static_cast<std::uint8_t>(size == 3 ? bytes[2] : 0)});
        const auto now = micros();
        for (const auto& item : echo.recent) {
            const auto entry = item.load();
            if ((entry & 0xffffff) == key && ((now - (entry >> 24)) & 0xffffffffffULL) < 30000) return true;
        }
        return false;
    }
    void reopen() noexcept {
        previous.reset();
        replacing = true;
        cancel();
    }
    bool sync(const std::shared_ptr<const Project>& project) {
        routes.collect();
        std::unique_lock guard(lock);
        if (seen == revision && previous.lock() == project) return !available.empty();
        seen = revision;
        previous = project;
        rows = inventory;
        auto ports = available;
        guard.unlock();
        const auto old = routes.current();
        auto next = std::make_unique<Table>();
        bool clash{};
        std::map<std::pair<std::string, unsigned>, MidiOutputRoute> patches;
        const auto audible = track_audibility(*project);
        for (std::size_t i = 0; i < project->tracks.size(); ++i) {
            const auto& track = project->tracks[i];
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
            const auto& endpoint = ports.at(route.device);
            const auto offset = std::ranges::find(rows, route.device, &Row::id)->offset;
            MidiOutputTarget dest{&endpoint->sender.producer(), 0, route.channel, route.msb, route.lsb, route.program, offset};
            std::array<bool, 64> used{};
            if (old) for (const auto& prior : *old) if (prior->endpoint == endpoint) {
                used[prior->dest.slot] = true;
                if (prior->id == track.id) dest.slot = prior->dest.slot;
            }
            std::shared_ptr<Route> kept;
            if (old) for (const auto& prior : *old)
                if (!replacing && prior->id == track.id && prior->dest == dest) kept = prior;
            if (!kept) {
                for (const auto& other : *next) if (other->endpoint == endpoint) used[other->dest.slot] = true;
                const auto free = std::ranges::find(used, false);
                if (free == used.end()) { full.store(true); continue; }
                dest.slot = static_cast<unsigned>(free - used.begin());
                kept = std::make_shared<Route>(track.id, endpoint, dest);
            }
            next->push_back(std::move(kept));
        }
        if (clash && !conflicting) conflict.store(true);
        conflicting = clash;
        replacing = false;
        if (old) for (const auto& prior : *old)
            if (std::ranges::find(*next, prior) == next->end()) prior->withdraw();
        if (!old || *old != *next) routes.publish(std::move(next));
        return !ports.empty();
    }
    void cancel() noexcept { reset.store(true); }
    void begin(std::uint64_t now, unsigned count, unsigned rate, bool playing) noexcept {
        current = routes.acquire();
        const bool jump = rate && time.observe(now, count, rate);
        const bool clear = reset.exchange(false) || jump || (was_playing && !playing);
        was_playing = playing;
        if (current) for (auto& route : *current) {
            if (clear) route->cancel();
            if (route->recall && !playing) route->recall = !route->dest.patch();
        }
    }
    void finish() noexcept {
        if (current) for (const auto& route : *current)
            if (route->withdrawn.load()) route->cancel();
        current = nullptr;
        routes.release();
    }
    void live(TrackId id, ProcessorEvent event) noexcept {
        if (current) for (auto& route : *current) if (route->id == id) {
            const auto& dest = route->dest;
            if (!dest.port->enqueue(output_message(dest.channel, event), {}, dest.slot)) route->cursor.reset();
        }
    }
    void render(const PlaybackPlan& plan, std::uint64_t frame, std::size_t count, std::size_t offset,
                std::uint64_t delay, unsigned latency, std::uint64_t end, bool restart) noexcept {
        if (current) for (auto& route : *current) {
            const auto part = std::ranges::find(plan.external, route->id, &PlaybackPlan::ExternalPart::id);
            if (part == plan.external.end()) {
                if (route->cursor.active()) route->cancel();
                if (route->recall || restart) route->recall = !route->dest.patch();
                continue;
            }
            route->recall = false;
            if (!route->cursor.block(route->dest, *part, time, plan.rate, frame, count, offset, delay,
                                     latency, end, restart)) route->cursor.reset();
        }
    }
};
}
