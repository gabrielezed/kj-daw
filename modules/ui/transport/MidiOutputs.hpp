#pragma once

#include "LiveInput.hpp"
#include <kj/midi_routing.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_data_structures/juce_data_structures.h>
#include <functional>
#include <map>
#include <mutex>

namespace kj::ui {

class MidiOutputs : public MidiRouting {
public:
    struct Row {
        std::string id, name;
        bool enabled{}, connected{}, opened{}, active{};
        int offset{};
        bool clock{};
        bool operator==(const Row&) const = default;
    };
    std::vector<Row> rows;
private:
    using Clock = std::chrono::steady_clock;
    static std::uint64_t micros() noexcept {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
    }
    MidiEchoFilter echo;
    struct Sink {
        std::unique_ptr<juce::MidiOutput> device;
        MidiEchoFilter* echo;
        std::atomic<std::uint64_t>* last;
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        std::function<void(MidiPacket)> observer{};
#endif
        void operator()(MidiPacket packet) {
            const auto time = micros();
            if (packet.status != 0xf8) last->store(time);
            if (packet.status < 0xf0) echo->remember(packet, time);
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
            if (observer) { observer(packet); return; }
#endif
            const juce::uint8 bytes[]{packet.status, packet.first, packet.second};
            device->sendMessageNow(juce::MidiMessage(bytes, static_cast<int>(packet.size())));
        }
    };
    struct Endpoint {
        std::atomic<std::uint64_t> last{};
        MidiSender<Sink> sender;
        Endpoint(std::unique_ptr<juce::MidiOutput> device, MidiEchoFilter& history)
            : sender(Sink{std::move(device), &history, &last}) {}
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        Endpoint(std::function<void(MidiPacket)> observer, MidiEchoFilter& history)
            : sender(Sink{{}, &history, &last, std::move(observer)}) {}
#endif
    };
    using EndpointHandle = std::shared_ptr<Endpoint>;
    juce::PropertiesFile* preferences{};
    std::mutex lock;
    std::map<std::string, Row> choices;
    std::map<std::string, EndpointHandle> available;
    std::vector<Row> inventory;
    std::uint64_t revision{}, seen{};
    std::weak_ptr<const Project> previous;
    std::jthread worker;
    Handover<Table> routes;
    bool replacing{};
    void poll(std::stop_token stop) {
        std::map<std::string, EndpointHandle> opened;
        std::vector<EndpointHandle> retiring;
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
                it->second->sender.producer().cancel_clock();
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
                // A musician can change a choice while enumeration is in flight.
                // Publish the current choice rather than the earlier snapshot.
                for (auto& row : next) if (const auto selected = choices.find(row.id); selected != choices.end()) {
                    row.enabled = selected->second.enabled;
                    row.offset = selected->second.offset;
                    row.clock = selected->second.clock;
                }
                if (available != opened || inventory != next) ++revision;
                available = opened;
                inventory = std::move(next);
            }
            std::erase_if(retiring, [](const auto& item) { return item.use_count() == 1; });
            std::this_thread::sleep_for(std::chrono::milliseconds(125));
        }
    }
    void load_preferences(juce::PropertiesFile* store) {
        preferences = store;
        if (store) if (auto xml = store->getXmlValue("midiOutputs"))
            for (auto* item : xml->getChildIterator()) {
                const auto id = item->getStringAttribute("id").toStdString();
                choices[id] = {id, item->getStringAttribute("name").toStdString(), item->getBoolAttribute("enabled"),
                               false, false, false, std::clamp(item->getIntAttribute("offset"), -250, 250),
                               item->getBoolAttribute("clock", false)};
            }
    }
public:
    void start(juce::PropertiesFile* store) {
        load_preferences(store);
        worker = std::jthread([this](std::stop_token stop) { poll(stop); });
    }
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    // Exercise saved choices without enumerating a musician's devices.
    void verify_start(juce::PropertiesFile* store) {
        load_preferences(store);
        for (const auto& [id, row] : choices) { (void)id; inventory.push_back(row); }
        ++revision;
    }
    // A port with Send clock on that hands its messages to the caller, on the sender thread.
    void verify_port(const std::string& id, std::function<void(MidiPacket)> observer) {
        std::scoped_lock guard(lock);
        const Row row{id, id, true, true, true, false, 0, true};
        choices[id] = row;
        inventory.push_back(row);
        available[id] = std::make_shared<Endpoint>(std::move(observer), echo);
        ++revision;
    }
#endif
    void configure(const Row& row, bool on, int offset, bool clock) {
        std::scoped_lock guard(lock);
        const auto prior = choices.find(row.id);
        if (prior != choices.end() && prior->second.clock &&
            (!on || !clock || prior->second.offset != offset)) {
            if (const auto port = available.find(row.id); port != available.end())
                withdraw_clock(routes.current(), &port->second->sender.producer());
        }
        choices[row.id] = {row.id, row.name, on, false, false, false, offset, clock};
        for (auto& item : inventory) if (item.id == row.id) {
            item.enabled = on;
            item.offset = offset;
            item.clock = clock;
        }
        ++revision;
        juce::XmlElement xml("outputs");
        for (const auto& [id, choice] : choices) {
            auto* item = xml.createNewChildElement("port");
            item->setAttribute("id", juce::String(id));
            item->setAttribute("name", juce::String(choice.name));
            item->setAttribute("enabled", choice.enabled);
            item->setAttribute("offset", choice.offset);
            item->setAttribute("clock", choice.clock);
        }
        if (preferences) preferences->setValue("midiOutputs", &xml);
    }
    bool echoed(MidiInputEchoGuard& guard, const juce::MidiMessage& data) const noexcept {
        const auto size = data.getRawDataSize();
        if (size != 2 && size != 3) return false;
        const auto* bytes = data.getRawData();
        return guard.echoed(echo, {bytes[0], bytes[1], static_cast<std::uint8_t>(size == 3 ? bytes[2] : 0)}, micros());
    }
    // Owner-thread transport commands stop the receiver without waiting for
    // another audio callback. The callback still resets its own cursors.
    void cancel_now() noexcept {
        {
            std::scoped_lock guard(lock);
            stop_clocks(routes.current());
            ++revision;
        }
        MidiRouting::cancel();
    }
    // Follows cancel_now once the cursor has its new place. The next block can
    // then join there, without waiting for the interface timer.
    void resume() {
        if (const auto project = previous.lock()) sync(project);
    }
    void reopen(std::uint64_t through = 0) noexcept {
        previous.reset();
        replacing = true;
        if (through) change_song(through);
        else cancel_now();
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
        Connections connected;
        for (const auto& row : rows) if (const auto it = ports.find(row.id); row.enabled && it != ports.end()) {
            auto* producer = &it->second->sender.producer();
            connected.emplace(row.id, Connection{{it->second, producer}, row.offset, row.clock});
        }
        const auto old = routes.current();
        auto next = prepare(*project, connected, old, std::exchange(replacing, false));
        if (!old || *old != *next) routes.publish(std::move(next));
        return !ports.empty();
    }
    void begin(std::uint64_t now, unsigned count, unsigned rate, bool playing, bool ended = false) noexcept {
        MidiRouting::begin(routes.acquire(), now, count, rate, playing, ended);
    }
    void finish() noexcept {
        MidiRouting::finish();
        routes.release();
    }
};
}
