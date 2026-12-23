#pragma once

#include "occurrences.hpp"
#include <tuple>
#include <algorithm>

namespace kj {
namespace {

void prepare_boundaries(PlaybackPlan& plan, const Project& project, bool looping) {
    if (!plan.boundaries.empty()) return;
    plan.looping = looping;
    const MeterIndex meter(project.meters);
    const auto append = [&](Tick tick) {
        plan.boundaries.push_back({plan.timing.frame(tick).value, plan.timing.tempo_at(tick), meter.position(tick).meter});
    };
    for (const auto& point : project.tempos) append(point.start);
    for (const auto& point : project.meters) append(point.start);
    std::ranges::stable_sort(plan.boundaries, {}, &MusicalBoundary::frame);
}

std::shared_ptr<ProcessorLane> activate_lane(std::uint64_t owner, SlotId slot,
                                             const InstrumentProvider& provider, const DeviceState& state, ProcessorSetup setup,
                                             ProcessorDomain* domain, std::stop_token stop,
                                             std::span<const ProcessorBinding> bindings) {
    const auto binding = std::ranges::find_if(bindings, [&](const ProcessorBinding& b) {
        return b.owner == owner && b.slot == slot && b.type == state.type;
    });
    // The callback may still be playing an adopted lane. Read only its immutable timing here.
    if (!setup.offline && binding != bindings.end() && binding->lane) return binding->lane;
    auto lane = std::make_shared<ProcessorLane>();
    lane->owner = owner;
    lane->slot = slot;
    lane->schema = provider.schema;
    lane->migrate_automation = provider.migrate_automation;
    for (const auto& parameter : provider.parameters)
        if (parameter.scale != ParameterScale::normalized)
            lane->automation_ranges.push_back({std::string(parameter.id), parameter.scale, parameter.minimum, parameter.maximum});
    ProcessorTiming timing{};
    if (!setup.offline && binding != bindings.end()) {
        lane->monitor = binding->health;
        timing = binding->timing;
        lane->affinity = provider.affinity;
    }
    if (!lane->monitor || lane->monitor->fault.load() == ProcessorFault::none) {
        try {
            timing = lane->acquire(provider, state, setup, domain, stop);
        } catch (const Error& error) {
            // Capacity and validation failures still reject the complete preparation.
            if (!lane->monitor || error.code != ErrorCode::io) throw;
            check_audio_stop(stop);
            // Only an accepted publication may affect the live slot.
            lane->startup_failed = true;
        }
    }
    lane->latency = timing.latency;
    lane->tail = timing.tail;
    return lane;
}

void prepare_effects(PlaybackPlan& plan, const Project& project, std::uint64_t owner, const std::vector<Insert>& slots,
                     const DeviceCatalog& devices, bool looping, bool offline, std::stop_token stop,
                     ProcessorDomain* domain, std::uint64_t& tail, std::span<const ProcessorBinding> bindings) {
    bool any = false;
    for (const auto& slot : slots) {
        if (slot.bypass || slot.state.type.empty()) continue;
        const auto* provider = devices.processor_effect(slot.type);
        if (!provider) continue;
        if (plan.effect_lanes.size() == playback_max_effect_lanes)
            throw RenderLimitError("effectLanes", std::to_string(plan.effect_lanes.size() + 1),
                                   std::to_string(playback_max_effect_lanes));
        check_audio_stop(stop);
        prepare_boundaries(plan, project, looping);
        auto lane = activate_lane(owner, slot.id, *provider, devices.effective_effect(slot.state),
                                  {plan.rate, playback_block, 2, offline}, domain, stop, bindings);
        // Serial inserts add their tails. Unknown or infinite tails consume the whole cap.
        const auto cap = std::uint64_t{plan.rate} * playback_effect_tail_seconds;
        tail = std::min(cap, tail + (lane->tail < 0 ? cap : std::min<std::uint64_t>(cap, static_cast<std::uint64_t>(lane->tail))));
        if (lane->tail < 0 || static_cast<std::uint64_t>(lane->tail) > cap) plan.effect_tail_truncated = true;
        plan.effect_lanes.push_back(std::move(lane));
        any = true;
    }
    if (any && owner != 0) {
        const auto channel = std::ranges::find(plan.tracks, TrackId{owner});
        if (channel != plan.tracks.end())
            plan.effect_channels.push_back(static_cast<std::uint16_t>(channel - plan.tracks.begin()));
    }
}

struct PlanClock final : MusicalClock {
    explicit PlanClock(const TempoIndex& index) noexcept : timing(index) {}
    std::uint64_t frame(Tick at) const noexcept override { return timing.frame(at).value; }
    Tick tick(std::uint64_t at) const noexcept override { return timing.tick({at}); }
    const TempoIndex& timing;
};

// The stage hears the arrangement `upstream` frames behind the mix frame (ADR-031), so its
// musical context is offset by that delay and split at tempo and meter boundaries.
bool process_effect(const PlaybackPlan& plan, ProcessorLane& lane, std::uint64_t first, std::uint64_t upstream,
                    std::span<float> left, std::span<float> right, std::chrono::steady_clock::time_point deadline,
                    std::span<const float> key_left = {}, std::span<const float> key_right = {}) noexcept {
    if (lane.block_muted || !lane.instance) {
        std::ranges::fill(left, 0.f);
        std::ranges::fill(right, 0.f);
        return true;
    }
    if (first != lane.next) lane.instance->reset();
    lane.next = first + left.size();
    const PlanClock clock(plan.timing);
    for (auto mixed = first; !left.empty();) {
        // Until the delayed signal arrives the stage processes silence at position zero.
        const auto arrived = mixed >= upstream;
        const auto frame = arrived ? mixed - upstream : 0;
        const auto boundary = std::ranges::upper_bound(plan.boundaries, frame, {}, &MusicalBoundary::frame);
        const auto& musical = *std::prev(boundary);
        auto count = left.size();
        if (!arrived) count = std::min(count, static_cast<std::size_t>(upstream - mixed));
        else if (boundary != plan.boundaries.end()) count = std::min(count, static_cast<std::size_t>(boundary->frame - frame));
        const auto position = plan.timing.tick({frame});
        lane.instance->process({frame, position, plan.timing.tempo_at(position), musical.meter.numerator,
                                musical.meter.denominator, plan.looping, deadline, &clock,
                                key_left.first(std::min(count, key_left.size())),
                                key_right.first(std::min(count, key_right.size()))}, {}, left.first(count), right.first(count));
        if (!key_left.empty()) {
            key_left = key_left.subspan(count);
            key_right = key_right.subspan(count);
        }
        mixed += count;
        left = left.subspan(count);
        right = right.subspan(count);
    }
    lane.observe();
    return !lane.instance->timing_changed();
}

void prepare_processor(PlaybackPlan& plan, const InstrumentProvider& provider, const DeviceState& state,
                       const Project& project, TrackId id, std::span<const SourceOccurrence> placements,
                       std::size_t limit, bool looping, bool offline, std::stop_token stop, ProcessorDomain* domain,
                       std::optional<std::pair<std::uint64_t, std::uint64_t>> active_frames,
                       std::span<const ProcessorBinding> bindings) {
    if (plan.processors.size() >= 16)
        throw RenderLimitError("processorTracks", std::to_string(plan.processors.size() + 1), "16");
    if (plan.tracks.size() == playback_max_tracks)
        throw RenderLimitError("tracks", std::to_string(plan.tracks.size() + 1), std::to_string(playback_max_tracks));
    ProcessorTrack track;
    track.channel = static_cast<std::uint16_t>(plan.tracks.size());
    const auto frame = [&](Tick tick) { return plan.timing.frame(tick).value; };
    for (const auto& [source, start] : placements) {
        for (const auto& note : source->notes) {
            check_audio_stop(stop);
            const auto& data = note.data;
            const auto begin = frame({start.value + data.start.value});
            const auto end = frame({start.value + data.start.value + data.duration.value});
            if (begin == end) continue;
            if (active_frames && (begin < active_frames->first || begin >= active_frames->second)) continue;
            if (plan.voices.size() + plan.processor_notes >= limit)
                throw RenderLimitError("soundingOccurrences", std::to_string(plan.voices.size() + plan.processor_notes + 1),
                                       std::to_string(limit));
            const auto token = ++plan.processor_notes;
            track.events.push_back({begin, {0, data.pitch, data.velocity, token, true}});
            track.events.push_back({end, {0, data.pitch, 0, token, false}});
        }
    }
    if (track.events.empty()) return;
    std::ranges::sort(track.events, [&stop](const auto& a, const auto& b) {
        check_audio_stop(stop);
        return std::tie(a.frame, a.message.on, a.message.occurrence) <
               std::tie(b.frame, b.message.on, b.message.occurrence);
    });
    constexpr auto capacity = std::tuple_size_v<decltype(MixScratch::events)>;
    for (auto i = capacity; i < track.events.size(); ++i)
        if (track.events[i].frame - track.events[i - capacity].frame < playback_block)
            throw RenderLimitError("blockEvents", std::to_string(capacity + 1), std::to_string(capacity));

    prepare_boundaries(plan, project, looping);
    check_audio_stop(stop);
    track.lane = activate_lane(id.value, {}, provider, state,
                               {plan.rate, playback_block, 2, offline}, domain, stop, bindings);
    const ProcessorTiming timing{track.lane->latency, track.lane->tail};
    const auto max_tail = std::uint64_t(plan.rate) * provider.post_note_seconds;
    if (timing.latency > playback_block)
        throw RenderLimitError("processorLatency", std::to_string(timing.latency), std::to_string(playback_block));
    if (timing.tail < 0 || static_cast<std::uint64_t>(timing.tail) > max_tail)
        throw RenderLimitError("processorTail", std::to_string(timing.tail), std::to_string(max_tail));
    plan.frames = std::max(plan.frames, track.events.back().frame + static_cast<std::uint64_t>(timing.tail));
    plan.tracks.push_back(id);
    plan.processors.push_back(std::move(track));
}

void check_combined_polyphony(const PlaybackPlan& plan, std::stop_token stop) {
    if (plan.processors.empty()) return;
    std::vector<std::pair<std::uint64_t, bool>> edges;
    edges.reserve(2 * (plan.voices.size() + plan.processor_notes));
    for (const auto& voice : plan.voices) {
        edges.emplace_back(voice.begin, true);
        edges.emplace_back(voice.tail_end, false);
    }
    for (const auto& track : plan.processors)
        for (const auto& event : track.events) edges.emplace_back(event.frame, event.message.on);
    std::ranges::sort(edges, [&stop](const auto& a, const auto& b) {
        check_audio_stop(stop);
        return a < b;
    });
    std::size_t active = 0;
    for (const auto& edge : edges) {
        if (edge.second) ++active;
        else --active;
        if (active > playback_max_simultaneous)
            throw RenderLimitError("simultaneousVoices", std::to_string(active),
                                   std::to_string(playback_max_simultaneous));
    }
}

bool process_track(const PlaybackPlan& plan, const ProcessorTrack& track, std::uint64_t first,
                   std::span<float> left, std::span<float> right, MixScratch& work) noexcept {
    auto& lane = *track.lane;
    if (lane.block_muted || !lane.instance) {
        std::ranges::fill(left, 0.f);
        std::ranges::fill(right, 0.f);
        return true;
    }
    const PlanClock clock(plan.timing);
    const auto run = [&](std::uint64_t frame, std::span<float> l, std::span<float> r) {
        auto event = std::ranges::lower_bound(track.events, frame, {}, &ProcessorTrack::Event::frame);
        while (!l.empty()) {
            const auto boundary = std::ranges::upper_bound(plan.boundaries, frame, {}, &MusicalBoundary::frame);
            const auto& musical = *std::prev(boundary);
            const auto count = boundary == plan.boundaries.end() ? l.size() :
                std::min(l.size(), static_cast<std::size_t>(boundary->frame - frame));
            std::size_t n = 0;
            while (event != track.events.end() && event->frame < frame + count) {
                work.events[n] = event->message;
                work.events[n++].offset = static_cast<unsigned>(event->frame - frame);
                ++event;
            }
            const auto position = plan.timing.tick({frame});
            lane.instance->process({frame, position, plan.timing.tempo_at(position), musical.meter.numerator,
                                    musical.meter.denominator, plan.looping, work.deadline, &clock},
                                   std::span(work.events).first(n), l.first(count), r.first(count));
            frame += count;
            l = l.subspan(count);
            r = r.subspan(count);
        }
    };
    const auto version = lane.version.load();
    if (first != lane.next || lane.primed_version != version) {
        lane.primed_version = version;
        lane.instance->reset();
        if (lane.latency) {
            std::array<float, playback_block> discard_l{}, discard_r{};
            run(first, std::span(discard_l).first(lane.latency), std::span(discard_r).first(lane.latency));
        }
    }
    run(first + lane.latency, left, right);
    lane.next = first + left.size();
    lane.observe();
    return !lane.instance->timing_changed();
}

} // namespace
} // namespace kj
