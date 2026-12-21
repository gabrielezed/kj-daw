#pragma once

#include <kj/playback.hpp>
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
class EffectHosting {
    struct Restart {
        std::shared_ptr<const Project> source;
        std::shared_ptr<EffectHealth> health;
        std::uint64_t generation;
        ProcessorLease lease;
        ProcessorTiming timing{};
        ProcessorFault failure{ProcessorFault::startup};
        std::atomic<bool> done{};
        std::jthread worker;

        Restart(std::shared_ptr<const Project> project, const EffectBinding& binding, const DeviceState& state,
                const DeviceCatalog& devices, ProcessorDomain& domain, unsigned rate)
            : source(std::move(project)), health(binding.health), generation(binding.generation),
              worker([this, state, devices, rate, &domain](std::stop_token token) {
                  try {
                      const auto* provider = devices.processor_effect(state.type);
                      if (provider && provider->isolated_processing) {
                          timing = lease.acquire(*provider, devices.effective_effect(state),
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
    std::vector<EffectBinding> slots;

    static const std::vector<Insert>* chain(const Project& project, std::uint64_t channel) {
        if (!channel) return &project.master_inserts;
        for (const auto& track : project.tracks) if (track.id.value == channel) return &track.inserts;
        for (const auto& group : project.groups) if (group.id.value == channel) return &group.inserts;
        return nullptr;
    }

    static EffectLane* locate(const PlaybackPlan* plan, const EffectBinding& binding) {
        if (plan)
            for (const auto& lane : plan->effect_lanes)
                if (lane->monitor == binding.health) return lane.get();
        return nullptr;
    }

public:
    const auto& bindings() const { return slots; }
    void cancel() {
        if (job) {
            job->worker.request_stop();
            if (job->done.load()) job.reset();
        }
    }
    bool drained() { cancel(); return !job; }
    void clear() { cancel(); slots.clear(); }

    void observe(const Project& project, const DeviceCatalog& devices) {
        std::vector<EffectBinding> next;
        const auto append = [&](std::uint64_t channel, const std::vector<Insert>& inserts) {
            for (const auto& insert : inserts) {
                if (insert.state.type.empty()) continue;
                const auto* provider = devices.processor_effect(insert.type);
                if (!provider || !provider->isolated_processing) continue;
                const auto found = std::ranges::find_if(slots, [&](const auto& b) {
                    return b.owner == channel && b.slot == insert.id && b.type == insert.type;
                });
                if (found != slots.end()) next.push_back(*found);
                else next.push_back({channel, insert.id, insert.type, std::make_shared<EffectHealth>(), {}, ++serial});
            }
        };
        for (const auto& t : project.tracks) append(t.id.value, t.inserts);
        for (const auto& g : project.groups) append(g.id.value, g.inserts);
        append(0, project.master_inserts);
        slots.swap(next);
    }

    void published(const PlaybackPlan& plan) {
        for (auto& b : slots) {
            if (const auto* lane = locate(&plan, b)) {
                if (lane->startup_failed) b.health->latch(ProcessorFault::startup);
                b.generation = ++serial;
                b.timing = {lane->latency, lane->tail};
            }
        }
    }

    void service(const PlaybackPlan* plan, const Project* project, bool stable) {
        if (job && (!stable || job->source.get() != project)) cancel();
        if (job && job->worker.get_stop_token().stop_requested()) cancel();
        for (auto& b : slots) {
            auto* lane = locate(plan, b);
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
        const auto* inserts = chain(*project, channel);
        if (!inserts) return false;
        const auto item = std::ranges::find(*inserts, slot, &Insert::id);
        if (item == inserts->end() || item->bypass || item->type != type) return false;
        for (const auto& b : slots) {
            if (b.owner != channel || b.slot != slot || b.type != type || b.generation != generation ||
                b.health->fault.load() == ProcessorFault::none || !locate(&plan, b)) continue;
            job = std::make_unique<Restart>(project, b, item->state, devices, domain, plan.rate);
            return true;
        }
        return false;
    }

    std::vector<HostingRecord> read(const Project& project, const PlaybackPlan* plan, bool starting,
                                    bool stable, std::uint64_t schedule) const {
        std::vector<HostingRecord> records;
        for (const auto& b : slots) {
            const auto* inserts = chain(project, b.owner);
            if (!inserts) continue;
            const auto item = std::ranges::find(*inserts, b.slot, &Insert::id);
            if (item == inserts->end() || item->type != b.type || item->bypass) continue;
            const auto fault = b.health->fault.load();
            const auto* lane = locate(plan, b);
            if (!lane && !starting && fault == ProcessorFault::none) continue;
            const bool restarting = job && job->health == b.health && job->generation == b.generation;
            const auto* phase = restarting ? "restarting" : fault == ProcessorFault::timeout ? "hung" :
                fault != ProcessorFault::none ? "faulted" : lane ? "running" : "starting";
            records.push_back({b.owner, b.slot, b.type, b.generation, "isolated", phase, fault_reason(fault),
                b.health->faults.load(), b.health->underruns.load(),
                stable && lane && !job && fault != ProcessorFault::none});
        }
        if (plan && stable) {
            for (const auto& lane : plan->processors) {
                const auto track = plan->tracks[lane->channel];
                const auto it = std::ranges::find(project.tracks, track, &Track::id);
                if (it != project.tracks.end())
                    records.push_back({track.value, {}, it->instrument.type, schedule, "in-process", "running", ""});
            }
        }
        return records;
    }
};
} // namespace kj::ui
