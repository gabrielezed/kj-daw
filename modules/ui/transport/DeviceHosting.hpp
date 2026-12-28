#pragma once

#include <kj/playback.hpp>
#include <map>
#include <thread>

namespace kj::ui {

struct HostingRecord {
    std::uint64_t channel;
    SlotId slot;
    std::string type;
    std::uint64_t generation;
    const char* mode;
    const char* state;
    const char* reason;
    std::uint64_t faults{}, underruns{};
    bool restartable{};
    std::optional<DeviceLoad> load{};
};

// ADR-103: a measured device of the live mix. Slot zero is the instrument of the track.
struct LoadRecord {
    std::uint64_t channel;
    SlotId slot;
    std::string type;
    DeviceLoad load;
};

inline const char* fault_reason(ProcessorFault fault) noexcept {
    switch (fault) {
    case ProcessorFault::none: return "";
    case ProcessorFault::exited: return "Host exited";
    case ProcessorFault::timeout: return "Host unresponsive";
    case ProcessorFault::invalid_reply: return "Invalid host reply";
    case ProcessorFault::communication: return "Host communication failed";
    case ProcessorFault::startup: return "Host startup or restore failed";
    case ProcessorFault::capacity: return "Host budget exhausted";
    case ProcessorFault::timing: return "Processor timing changed";
    }
    return "Processor unavailable";
}

// Message-thread registry for one workspace. Active and pending schedules share
// only the fault latch and counters. No processor or project enters a reply.
// Isolated devices have a health latch. Native ones share the process, so they have none.
class DeviceHosting {
    struct Restart {
        std::shared_ptr<const Project> source;
        std::shared_ptr<LiveHealth> health;
        std::uint64_t generation;
        ProcessorLease lease;
        ProcessorTiming timing{};
        ProcessorFault failure{ProcessorFault::startup};
        std::atomic<bool> done{};
        std::jthread worker;

        Restart(std::shared_ptr<const Project> project, const ProcessorBinding& binding, const DeviceState& state,
                const DeviceCatalog& devices, ProcessorDomain& domain, unsigned rate)
            : source(std::move(project)), health(binding.health), generation(binding.generation),
              worker([this, state, devices, rate, &domain, instrument = !binding.slot.value](std::stop_token token) {
                  try {
                      const auto* provider = instrument ? devices.resolve(state) : devices.processor_effect(state.type);
                      if (provider && provider->isolated_processing) {
                          timing = lease.acquire(*provider, instrument ? devices.effective(state) : devices.effective_effect(state),
                              {rate, playback_block, 2, false}, &domain, token);
                          failure = ProcessorFault::none;
                      }
                  } catch (const Error& e) {
                      if (e.code == ErrorCode::limit) failure = ProcessorFault::capacity;
                  } catch (...) { /* A cancelled or failed attempt cannot replace the muted slot. */ }
                  done.store(true);
              }) {}
    };

    std::unique_ptr<Restart> job;
    std::uint64_t serial{};
    // The last published lane and the exact request it satisfies. The registry never keeps a
    // lane alive: schedules own it, and the last one to go retires the device.
    struct Slot : ProcessorBinding {
        std::weak_ptr<ProcessorLane> live{};
        DeviceState state{};
        unsigned rate{};
        bool in_place{};
        // ADR-065: what the running in-place device holds, with every parameter present. `dirty` while that differs
        // from `state`, because of a preview or a change that the device could only take in part.
        DeviceState held{};
        bool in_place_audio{}; // ADR-096: `audio` then follows what the running device was given.
        bool dirty{};
        std::vector<DeviceParameter> listening{}; // ADR-067: what differs from the defaults. Never part of a project.
    };
    std::vector<Slot> slots;
    // The meters of the published mix. They outlive its replacements while the same device stays in the slot.
    struct Load { std::string type; std::shared_ptr<LoadMeter> meter; };
    std::map<std::pair<std::uint64_t, std::uint64_t>, Load> loads;

    static const std::vector<Insert>* chain(const Project& project, std::uint64_t channel) {
        if (!channel) return &project.master_inserts;
        for (const auto& track : project.tracks) if (track.id.value == channel) return &track.inserts;
        for (const auto& group : project.groups) if (group.id.value == channel) return &group.inserts;
        return nullptr;
    }

    static const DeviceState* current_state(const Project& project, std::uint64_t channel, SlotId slot) {
        if (!slot.value) {
            const auto track = std::ranges::find(project.tracks, TrackId{channel}, &Track::id);
            return track == project.tracks.end() ? nullptr : &track->instrument;
        }
        const auto* item = find_insert(project, channel, slot);
        return !item || item->bypass ? nullptr : &item->state;
    }

    static std::shared_ptr<ProcessorLane> locate(const PlaybackPlan* plan, const ProcessorBinding& binding) {
        if (!plan) return nullptr;
        if (!binding.slot.value) {
            for (const auto& track : plan->processors)
                if (matches(*track.lane, binding)) return track.lane;
        } else {
            for (const auto& lane : plan->effect_lanes)
                if (matches(*lane, binding)) return lane;
        }
        return nullptr;
    }
    static bool matches(const ProcessorLane& lane, const ProcessorBinding& binding) {
        return lane.monitor == binding.health && lane.owner == binding.owner && lane.slot == binding.slot;
    }
    static bool automated(const MixPlan& mix, const ProcessorLane* lane, std::string_view parameter) {
        const auto drives = [&](const ParameterAutomation& driven) { return driven.lane == lane && driven.parameter == parameter; };
        return std::ranges::any_of(mix.parameters, drives) || std::ranges::any_of(mix.points, drives);
    }
    const Slot* editable(std::uint64_t channel, SlotId slot) const {
        const auto found = std::ranges::find_if(slots, [&](const Slot& b) { return b.in_place && b.owner == channel && b.slot == slot; });
        return found == slots.end() ? nullptr : &*found;
    }
    Slot* editable(std::uint64_t channel, SlotId slot) { return const_cast<Slot*>(std::as_const(*this).editable(channel, slot)); }
    // The content bound to a device, as a running lane remembers it. Restored audio has the same binding and other content.
    static std::vector<std::shared_ptr<const void>> content(const Project& project, const InstrumentProvider& provider, const DeviceState& state) {
        std::vector<std::shared_ptr<const void>> owners;
        for (const auto& audio : available_device_audio(project, provider, state)) owners.push_back(audio.owner);
        return owners;
    }
    static const InstrumentProvider* provider_of(const DeviceCatalog& devices, const Slot& b, const DeviceState& state) {
        return b.slot.value ? devices.processor_effect(state.type) : devices.resolve(state);
    }
    // False when the running device still has other audio than the project.
    static bool same_audio(const Project& project, const DeviceCatalog& devices, const Slot& b, const DeviceState& state) {
        if (!b.audio) return true;
        const auto* provider = provider_of(devices, b, state);
        return !provider || content(project, *provider, state) == *b.audio;
    }
    static DeviceState complete(const DeviceCatalog& devices, const Slot& b, const DeviceState& state) {
        return b.slot.value ? devices.effective_effect(state) : devices.effective(state);
    }

public:
    static const Insert* find_insert(const Project& project, std::uint64_t channel, SlotId slot) {
        const auto* inserts = chain(project, channel);
        if (!inserts) return nullptr;
        const auto item = std::ranges::find(*inserts, slot, &Insert::id);
        return item == inserts->end() ? nullptr : &*item;
    }

    void cancel() {
        if (job) {
            job->worker.request_stop();
            if (job->done.load()) job.reset();
        }
    }
    bool drained() { cancel(); return !job; }
    void clear() { cancel(); slots.clear(); loads.clear(); }

    void observe(const Project& project, const DeviceCatalog& devices) {
        std::vector<Slot> next;
        const auto append = [&](std::uint64_t channel, SlotId slot, const DeviceState& state) {
            if (state.type.empty()) return;
            const auto* provider = slot.value ? devices.processor_effect(state.type) : devices.resolve(state);
            // A native effect can move to the next schedule unchanged, and a device edited in place also with new values.
            if (!provider || !(provider->isolated_processing || provider->in_place_changes || slot.value)) return;
            const auto found = std::ranges::find_if(slots, [&](const auto& b) {
                return b.owner == channel && b.slot == slot && b.type == state.type;
            });
            if (found != slots.end()) next.push_back(*found);
            else {
                auto& created = next.emplace_back();
                static_cast<ProcessorBinding&>(created) = {channel, slot, state.type,
                    provider->isolated_processing ? std::make_shared<LiveHealth>() : nullptr, {}, ++serial};
                created.in_place = provider->in_place_changes;
                created.in_place_audio = provider->in_place_changes && provider->in_place_audio;
            }
        };
        const auto inserts = [&](std::uint64_t channel, const std::vector<Insert>& items) {
            for (const auto& item : items) append(channel, item.id, item.state);
        };
        for (const auto& t : project.tracks) {
            append(t.id.value, {}, t.instrument);
            inserts(t.id.value, t.inserts);
        }
        for (const auto& g : project.groups) inserts(g.id.value, g.inserts);
        inserts(0, project.master_inserts);
        slots.swap(next);
    }

    // Requests for the next schedule. A running lane is offered for adoption when a fresh device
    // would be identical: same state and rate, healthy, and no automated value left behind.
    std::vector<ProcessorBinding> prepare(const Project& project, const MixPlan* mix, unsigned rate) const {
        std::vector<ProcessorBinding> requests;
        for (const auto& b : slots) {
            ProcessorBinding request = b;
            const auto lane = mix ? b.live.lock() : nullptr;
            const auto* state = current_state(project, b.owner, b.slot);
            if (lane && state && *state == b.state && !b.dirty && rate == b.rate && lane->monitor == b.health &&
                (!b.health || b.health->fault.load() == ProcessorFault::none) && lane->instance && !lane->capture &&
                !lane->instance->disconnected() && keeps_automation(*mix, project, lane.get()))
                request.lane = lane;
            requests.push_back(std::move(request));
        }
        return requests;
    }

    // An adopted lane keeps its generation: the instance did not change.
    void published(const PlaybackPlan& plan, const Project& project, const DeviceCatalog& devices = empty_device_catalog) {
        for (auto& b : slots) {
            const auto lane = locate(&plan, b);
            if (!lane) continue;
            if (lane->startup_failed && b.health) b.health->latch(ProcessorFault::startup);
            b.timing = {lane->latency, lane->tail};
            if (b.live.lock() == lane) continue;
            b.generation = ++serial;
            b.live = lane;
            b.rate = plan.rate;
            if (const auto* state = current_state(project, b.owner, b.slot)) {
                b.state = *state;
                if (b.in_place) b.held = complete(devices, b, *state);
                if (b.in_place_audio) b.audio = lane->audio;
            }
            b.dirty = false;
            if (lane->instance) for (const auto& [id, value] : b.listening) lane->instance->deliver(id, value);
        }
    }

    // Gives every device that the mix plays a load meter. Call before the mix is published.
    void measure(MixPlan& mix, const PlaybackPlan& plan, const Project& project) {
        decltype(loads) next;
        const auto meter = [&](std::uint64_t channel, SlotId slot, const std::string& type) {
            const std::pair key{channel, slot.value};
            const auto known = loads.find(key);
            const auto& load = next.insert_or_assign(key, known != loads.end() && known->second.type == type
                ? known->second : Load{type, std::make_shared<LoadMeter>()}).first->second;
            mix.loads.push_back(load.meter);
            return load.meter.get();
        };
        const auto effects = [&](std::uint64_t channel, std::vector<EffectStage>& stages) {
            for (auto& stage : stages)
                if (const auto* insert = find_insert(project, channel, stage.slot)) stage.load = meter(channel, stage.slot, insert->type);
        };
        std::vector<bool> plays(plan.tracks.size());
        for (const auto& track : plan.processors) plays[track.channel] = true;
        for (const auto& voice : plan.voices) plays[voice.channel] = true;
        std::size_t channel = 0;
        for (const auto& track : project.tracks) { // Channels are in track order.
            if (channel == mix.routes.size()) break;
            if (track.id != plan.tracks[channel]) continue;
            auto& route = mix.routes[channel];
            if (plays[channel++]) route.load = meter(track.id.value, {}, track.instrument.type.empty() ? plan.default_type : track.instrument.type);
            effects(track.id.value, route.chain);
        }
        for (auto& group : mix.groups) effects(group.id.value, group.chain);
        effects(0, mix.master_chain);
        loads.swap(next);
    }
    std::optional<DeviceLoad> load(std::uint64_t channel, SlotId slot) const {
        const auto found = loads.find({channel, slot.value});
        return found == loads.end() ? std::nullopt : found->second.meter->read();
    }
    // Every measured device that the project still has, by channel and slot.
    std::vector<LoadRecord> measured(const Project& project) const {
        std::vector<LoadRecord> records;
        for (const auto& [key, entry] : loads)
            if (const auto reading = entry.meter->read(); reading && current_state(project, key.first, SlotId{key.second}))
                records.push_back({key.first, SlotId{key.second}, entry.type, *reading});
        return records;
    }

    // ADR-065: brings the running in-place devices to the values of the project. A device that cannot take
    // all of them keeps `dirty`, so the next schedule starts a new one.
    void settle(const Project& project, const PlaybackPlan& plan, const MixPlan& mix, const DeviceCatalog& devices) {
        for (auto& b : slots) {
            if (!b.in_place) continue;
            const auto lane = b.live.lock();
            const auto* state = current_state(project, b.owner, b.slot);
            if (!lane || !state || locate(&plan, b) != lane || !lane->instance || lane->capture || (!b.dirty && *state == b.state && same_audio(project, devices, b, *state))) continue;
            const auto wanted = complete(devices, b, *state);
            b.dirty = true;
            if (wanted.type != b.held.type || wanted.schema != b.held.schema || wanted.opaque != b.held.opaque ||
                (!b.in_place_audio && wanted.audio_bindings != b.held.audio_bindings) ||
                !std::ranges::equal(wanted.parameters, b.held.parameters, {}, &DeviceParameter::id, &DeviceParameter::id)) continue;
            bool complete = true;
            if (b.in_place_audio) {
                const auto audio = available_device_audio(project, *provider_of(devices, b, wanted), wanted);
                std::vector<std::shared_ptr<const void>> owners;
                for (const auto& item : audio) owners.push_back(item.owner);
                if (owners != *b.audio || wanted.audio_bindings != b.held.audio_bindings) {
                    if (!lane->instance->deliver_audio(audio)) continue;
                    b.audio = std::move(owners);
                    b.held.audio_bindings = wanted.audio_bindings;
                }
            }
            for (std::size_t i = 0; i < wanted.parameters.size(); ++i) {
                const auto& [id, value] = wanted.parameters[i];
                if (value == b.held.parameters[i].value) continue;
                // An automation lane already decides this value.
                if (automated(mix, lane.get(), id) || lane->instance->deliver(id, value)) b.held.parameters[i].value = value;
                else complete = false;
            }
            if (!complete) continue;
            b.state = *state;
            b.dirty = false;
        }
    }
    // Whether the running device plays the project's values. Slot zero is the track's instrument. Empty when the device is
    // not edited in place.
    std::optional<bool> settled(const Project& project, std::uint64_t channel, SlotId slot, const PlaybackPlan& plan) const {
        const auto* b = editable(channel, slot);
        const auto lane = b ? b->live.lock() : nullptr;
        if (!lane || locate(&plan, *b) != lane) return {};
        const auto* state = current_state(project, channel, slot);
        return state && !b->dirty && *state == b->state;
    }
    // Plays a value before it is committed. Empty when the device is not edited in place.
    std::optional<bool> preview(std::uint64_t channel, SlotId slot, const PlaybackPlan& plan, const MixPlan& mix, std::string_view id,
                                const ParameterValue& value) {
        auto* b = editable(channel, slot);
        const auto lane = b ? b->live.lock() : nullptr;
        if (!lane || locate(&plan, *b) != lane || !lane->instance || lane->capture) return {};
        const auto held = std::ranges::find(b->held.parameters, id, &DeviceParameter::id);
        if (held == b->held.parameters.end()) return false;
        if (automated(mix, lane.get(), id)) return true;
        if (!lane->instance->deliver(id, value)) return false;
        held->value = value;
        b->dirty = true;
        return true;
    }

    // ADR-067: sets a listening control of a running effect. The next instance of the same slot receives it too.
    bool listen(std::uint64_t channel, SlotId slot, const PlaybackPlan* plan, const ParameterDescriptor& control, const ParameterValue& value) {
        auto* b = editable(channel, slot);
        if (!b) return false;
        std::erase_if(b->listening, [&](const DeviceParameter& entry) { return entry.id == control.id; });
        if (value != control.initial) b->listening.push_back({std::string(control.id), value});
        const auto lane = b->live.lock();
        return lane && locate(plan, *b) == lane && lane->instance && lane->instance->deliver(control.id, value);
    }
    std::vector<DeviceParameter> listening(std::uint64_t channel, SlotId slot) const {
        const auto* b = editable(channel, slot);
        return b ? b->listening : std::vector<DeviceParameter>{};
    }

    // The running instrument already reproduces this committed state.
    void acknowledge(const Project& project, TrackId track) {
        const auto* state = current_state(project, track.value, {});
        for (auto& b : slots)
            if (state && b.owner == track.value && !b.slot.value) {
                b.state = *state;
                b.dirty = false;
            }
    }

    void service(const PlaybackPlan* plan, const Project* project, bool stable) {
        if (job && (!stable || job->source.get() != project)) cancel();
        if (job && job->worker.get_stop_token().stop_requested()) cancel();
        for (auto& b : slots) {
            const auto lane = b.health ? locate(plan, b) : nullptr;
            if (!lane) continue;
            if (lane->instance && lane->instance->disconnected()) b.health->latch(ProcessorFault::exited);
            if (b.health->fault.load() == ProcessorFault::none) continue;
            if (lane->domain) {
                ProcessorLease withdrawn;
                if (!lane->exchange_muted(withdrawn)) continue;
            }
            if (!job || !job->done.load() || job->worker.get_stop_token().stop_requested() ||
                job->generation != b.generation || job->health != b.health) continue;
            auto failure = job->failure;
            if (failure == ProcessorFault::none &&
                (job->timing.latency != b.timing.latency || job->timing.tail != b.timing.tail))
                failure = ProcessorFault::timing;
            if (failure == ProcessorFault::none) {
                if (!lane->exchange_muted(job->lease)) continue;
                b.health->fault.store(ProcessorFault::none);
            } else {
                ++b.health->faults;
                b.health->fault.store(failure);
            }
            b.generation = ++serial;
            job.reset();
        }
    }

    bool restart(const std::shared_ptr<const Project>& project, const PlaybackPlan& plan,
                 const DeviceCatalog& devices, ProcessorDomain& domain, std::uint64_t channel,
                 SlotId slot, std::string_view type, std::uint64_t generation) {
        if (job) return false;
        const auto* state = current_state(*project, channel, slot);
        if (!state || state->type != type) return false;
        for (const auto& b : slots) {
            if (b.owner != channel || b.slot != slot || b.type != type || b.generation != generation || !b.health ||
                b.health->fault.load() == ProcessorFault::none || !locate(&plan, b)) continue;
            job = std::make_unique<Restart>(project, b, *state, devices, domain, plan.rate);
            return true;
        }
        return false;
    }

    std::vector<HostingRecord> read(const Project& project, const PlaybackPlan* plan, bool starting,
                                    bool stable, std::uint64_t schedule) const {
        std::vector<HostingRecord> records;
        for (const auto& b : slots) {
            const auto* state = current_state(project, b.owner, b.slot);
            if (!state || state->type != b.type || !b.health) continue;
            const auto fault = b.health->fault.load();
            const auto lane = locate(plan, b);
            if (!lane && !starting && fault == ProcessorFault::none) continue;
            const bool restarting = job && job->health == b.health && job->generation == b.generation;
            const auto* phase = restarting ? "restarting" : fault == ProcessorFault::timeout ? "hung" :
                fault != ProcessorFault::none ? "faulted" : lane ? "running" : "starting";
            records.push_back({b.owner, b.slot, b.type, b.generation, "isolated", phase, fault_reason(fault),
                b.health->faults.load(), b.health->underruns.load(),
                stable && lane && !job && fault != ProcessorFault::none,
                fault == ProcessorFault::none ? load(b.owner, b.slot) : std::nullopt});
        }
        if (plan && stable) {
            for (const auto& item : plan->processors) {
                if (item.lane->monitor) continue;
                const auto track = plan->tracks[item.channel];
                const auto it = std::ranges::find(project.tracks, track, &Track::id);
                if (it != project.tracks.end())
                    records.push_back({track.value, {}, it->instrument.type, schedule, "in-process", "running", "",
                        0, 0, false, load(track.value, {})});
            }
        }
        return records;
    }
};
} // namespace kj::ui
