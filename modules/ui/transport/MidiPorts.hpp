#pragma once

#include <kj/live_monitor.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_data_structures/juce_data_structures.h>
#include <map>
#include <mutex>
#include <thread>

namespace kj::ui {

inline std::uint64_t midi_time(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
}

// The driver may block opening an exclusive port. Only the polling thread
// touches JUCE devices. Neither real-time thread takes the inventory lock.
class MidiPorts {
public:
    struct Row {
        std::string id, name;
        bool enabled{}, connected{}, opened{}, active{};
        bool operator==(const Row&) const = default;
    };
    LiveInputs inputs;
    std::vector<Row> rows;
    void start(juce::PropertiesFile* store) {
        preferences = store;
        if (store) if (auto xml = store->getXmlValue("midiInputs"))
            for (auto* item : xml->getChildIterator())
                enabled[item->getStringAttribute("id").toStdString()] = item->getStringAttribute("name").toStdString();
        worker = std::jthread([this](std::stop_token stop) { poll(stop); });
    }
    void enable(const Row& row, bool on) {
        std::scoped_lock guard(lock);
        if (on) enabled[row.id] = row.name;
        else enabled.erase(row.id);
        juce::XmlElement xml("inputs");
        for (const auto& [id, name] : enabled) {
            auto* item = xml.createNewChildElement("port");
            item->setAttribute("id", juce::String(id));
            item->setAttribute("name", juce::String(name));
        }
        if (preferences) preferences->setValue("midiInputs", &xml);
        route_ports();
    }
    bool sync(const MidiRoute& next) {
        std::scoped_lock guard(lock);
        route = next;
        rows = inventory;
        route_ports();
        return !enabled.empty();
    }
private:
    struct Port final : juce::MidiInputCallback {
        LiveInputs* bus{};
        unsigned index{};
        std::atomic<unsigned> filter{17};
        std::atomic<std::uint64_t> last{};
        std::unique_ptr<juce::MidiInput> device;
        void handleIncomingMidiMessage(juce::MidiInput*, const juce::MidiMessage& data) override {
            const auto time = midi_time();
            const auto event = parse_midi_input({data.getRawData(), static_cast<std::size_t>(data.getRawDataSize())}, time);
            if (!event) return;
            last.store(time);
            const auto channel = filter.load();
            if ((!channel || channel == event->channel) && !bus->queues[index].push(*event))
                bus->overload.store(true);
        }
        void close() {
            filter.store(17);
            if (device) {
                device->stop();
                device.reset();
                bus->queues[index].reset();
            }
        }
    };
    juce::PropertiesFile* preferences{};
    std::mutex lock;
    std::map<std::string, std::string> enabled;
    MidiRoute route;
    std::vector<Row> inventory;
    std::array<Port, LiveInputs::slots-1> ports{};
    std::array<std::string, LiveInputs::slots-1> owners{};
    std::jthread worker;

    void route_ports() {
        for (std::size_t i = 0; i < ports.size(); ++i) {
            const auto& id = owners[i];
            const auto wanted = enabled.contains(id) && (route.input.empty() || route.input == id) ? route.channel : 17u;
            if (ports[i].filter.exchange(wanted) != wanted) inputs.queues[i+1].reset();
        }
    }
    void poll(std::stop_token stop) {
        while (!stop.stop_requested()) {
            const auto devices = juce::MidiInput::getAvailableDevices();
            std::vector<Row> list;
            for (const auto& info : devices)
                list.push_back({info.identifier.toStdString(), info.name.toStdString(), false, true});
            std::unique_lock guard(lock);
            for (const auto& [id, name] : enabled)
                if (std::ranges::find(list, id, &Row::id) == list.end()) list.push_back({id, name});
            for (std::size_t i = 0; i < ports.size(); ++i) {
                const auto found = std::ranges::find(list, owners[i], &Row::id);
                if (owners[i].empty() || (found != list.end() && found->connected && enabled.contains(owners[i]))) continue;
                owners[i].clear();
                guard.unlock();
                ports[i].close();
                guard.lock();
            }
            for (auto& row : list) {
                row.enabled = enabled.contains(row.id);
                if (!row.connected || !row.enabled) continue;
                auto slot = std::ranges::find(owners, row.id);
                if (slot == owners.end()) slot = std::ranges::find(owners, std::string{});
                if (slot == owners.end()) continue;
                *slot = row.id;
                auto& port = ports[static_cast<std::size_t>(slot-owners.begin())];
                if (!port.device) {
                    port.bus = &inputs;
                    port.index = static_cast<unsigned>(slot-owners.begin())+1;
                    guard.unlock();
                    port.device = juce::MidiInput::openDevice(juce::String(row.id), &port);
                    if (port.device) port.device->start();
                    guard.lock();
                }
                row.opened = port.device != nullptr;
                row.active = midi_time() - port.last.load() < 250000;
            }
            inventory = std::move(list);
            route_ports();
            guard.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(125));
        }
        for (auto& port : ports) port.close();
    }
};
}
