#pragma once

#include "expression.hpp"
#include "mix_worker.hpp"
#include "occurrences.hpp"
#include <atomic>
#include <limits>
#include <optional>
#include <set>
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
    // The callback may still be playing an adopted lane. Read only what never changes here.
    if (!setup.offline && binding != bindings.end() && binding->lane &&
        std::ranges::equal(binding->audio ? *binding->audio : binding->lane->audio, setup.audio, {}, {}, &ResolvedAudioAsset::owner))
        return binding->lane;
    auto lane = std::make_shared<ProcessorLane>();
    lane->owner = owner;
    lane->slot = slot;
    lane->schema = provider.schema;
    lane->migrate_automation = provider.migrate_automation;
    lane->migrate_parameter = provider.migrate_parameter;
    lane->in_place = provider.in_place_changes;
    lane->keeps_notes = provider.in_place_changes || provider.keeps_notes;
    lane->note_input = provider.note_input;
    for (const auto& audio : setup.audio) lane->audio.push_back(audio.owner);
    if (provider.timed_parameters)
        for (const auto& parameter : provider.parameters) lane->timed_parameters.emplace_back(parameter.id);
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
            const auto began = std::chrono::steady_clock::now();
            timing = lane->acquire(provider, state, setup, domain, stop);
            lane->startup = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began);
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

void prepare_effects(PlaybackPlan& plan, const Project& project, std::uint64_t owner, const std::vector<Insert>& slots, bool bypass,
                     const DeviceCatalog& devices, bool looping, bool offline, std::stop_token stop,
                     ProcessorDomain* domain, std::uint64_t& tail, std::span<const ProcessorBinding> bindings) {
    bool any = false;
    for (const auto& slot : sounding(slots, bypass && !plan.runs_bypassed)) {
        if (slot.state.type.empty()) continue;
        const auto* provider = devices.processor_effect(slot.type);
        if (!provider) continue;
        if (plan.effect_lanes.size() == playback_max_effect_lanes)
            throw RenderLimitError("effectLanes", std::to_string(plan.effect_lanes.size() + 1),
                                   std::to_string(playback_max_effect_lanes));
        check_audio_stop(stop);
        prepare_boundaries(plan, project, looping);
        // An effect runs without audio that is missing, and an export refuses it (require_effect_audio).
        const auto audio = available_device_audio(project, *provider, slot.state);
        auto lane = activate_lane(owner, slot.id, *provider, devices.effective_effect(slot.state),
                                  {plan.rate, playback_block, 2, offline, audio}, domain, stop, bindings);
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

// Writes the points of the lanes that fall into a part of a block (ADR-066). `start` adds one at its first frame, for a
// device that begins there. A value that the device already has is left out.
std::size_t automation_points(std::span<const ParameterAutomation> lanes, std::uint64_t frame, std::size_t count, bool start,
                              std::span<ProcessorParameter> points) noexcept {
    std::size_t written = 0;
    const auto write = [&](std::uint64_t at, bool always) {
        for (const auto& lane : lanes) {
            const auto position = std::clamp(lane.curve.at(at), 0.0f, 1.0f);
            if ((position == lane.delivered && !always) || written == points.size()) continue;
            lane.delivered = position;
            points[written++] = {static_cast<unsigned>(at - frame), lane.index,
                                 std::clamp(scale_value(lane.scale, lane.minimum, lane.maximum, position), lane.minimum, lane.maximum)};
        }
    };
    if (start) write(frame, true);
    for (auto at = (frame + parameter_point_frames - 1) / parameter_point_frames * parameter_point_frames; at < frame + count;
         at += parameter_point_frames)
        if (!start || at != frame) write(at, false);
    return written;
}

// The points of one device lie next to each other.
std::span<const ParameterAutomation> lanes_of(std::span<const ParameterAutomation> automation, const ProcessorLane& lane) noexcept {
    const auto begin = std::ranges::find(automation, &lane, &ParameterAutomation::lane);
    return {begin, std::find_if(begin, automation.end(), [&](const auto& item) { return item.lane != &lane; })};
}

void prepare_note_feed(PlaybackPlan& plan, TrackId track, std::span<const SourceOccurrence> placements,
                       std::optional<std::pair<std::uint64_t, std::uint64_t>> active_frames, std::uint64_t last_frame, std::stop_token stop) {
    plan.note_feeds.push_back({track, {}});
    auto& feed = plan.note_feeds.back();
    const auto frame = [&](std::int64_t tick) { return plan.timing.frame({tick}).value; };
    std::uint64_t token{};
    for (const auto& [source, start] : placements)
        for (const auto& note : source->notes) {
            check_audio_stop(stop);
            const auto& data = note.data;
            const auto begin = frame(start.value + data.start.value);
            const auto end = std::min(frame(start.value + data.start.value + data.duration.value), last_frame);
            if (begin >= end || (active_frames && (end <= active_frames->first || begin >= active_frames->second))) continue;
            feed.events.push_back({begin, {0, data.pitch, data.velocity, ++token, true}, end});
            feed.events.push_back({end, {0, data.pitch, 0, token, false}});
        }
    std::ranges::stable_sort(feed.events, {}, [](const ProcessorTrack::Event& event) {
        return std::tuple(event.frame, event.message.on, event.message.occurrence);
    });
    if (feed.events.size() > std::numeric_limits<std::uint32_t>::max()) throw Error(ErrorCode::limit, "Too many processor events");
    constexpr auto capacity = MixScratch::event_capacity - 2 * NoteFeed::history - NoteFeed::held;
    for (auto i = capacity; i < feed.events.size(); ++i)
        if (feed.events[i].frame - feed.events[i - capacity].frame < playback_block)
            throw RenderLimitError("blockEvents", std::to_string(capacity + 1), std::to_string(capacity));
    std::vector<std::uint32_t> sounding;
    for (std::size_t i = 0; i < feed.events.size(); ++i) {
        if (i % NoteFeed::history == 0) {
            check_audio_stop(stop);
            const auto kept = std::min(sounding.size(), NoteFeed::held);
            feed.sounding.emplace_back(sounding.end() - static_cast<std::ptrdiff_t>(kept), sounding.end());
        }
        const auto& message = feed.events[i].message;
        if (message.on) sounding.push_back(static_cast<std::uint32_t>(i));
        else std::erase_if(sounding, [&](std::uint32_t at) { return feed.events[at].message.occurrence == message.occurrence; });
    }
    static std::atomic<std::uint64_t> serial{};
    feed.serial = ++serial;
}

// Writes the notes of a part of a block, after the recent past when the device needs it. Audio thread.
std::size_t note_events(const NoteFeed& feed, std::uint64_t frame, std::size_t count, bool history,
                        std::span<ProcessorEvent> events) noexcept {
    std::size_t written = 0;
    auto next = static_cast<std::size_t>(std::ranges::lower_bound(feed.events, frame, {}, &ProcessorTrack::Event::frame) - feed.events.begin());
    if (history && next) {
        const auto write = [&](std::size_t at) {
            events[written] = feed.events[at].message;
            events[written++].age = frame - feed.events[at].frame;
        };
        const auto block = (next - 1) / NoteFeed::history, first = block ? block - 1 : 0;
        for (const auto at : feed.sounding[first]) write(at);
        for (auto at = first * NoteFeed::history; at < next; ++at) write(at);
    }
    for (; next < feed.events.size() && feed.events[next].frame < frame + count && written < events.size(); ++next) {
        events[written] = feed.events[next].message;
        events[written++].offset = static_cast<unsigned>(feed.events[next].frame - frame);
    }
    return written;
}

// The stage hears the arrangement `upstream` frames behind the mix frame (ADR-031), so its
// musical context is offset by that delay and split at tempo and meter boundaries.
bool process_effect(const PlaybackPlan& plan, ProcessorLane& lane, std::span<const ParameterAutomation> automation,
                    std::uint64_t first, std::uint64_t upstream, std::span<float> left, std::span<float> right, MixNodeScratch& work,
                    const NoteFeed* notes = nullptr, std::span<const float> key_left = {}, std::span<const float> key_right = {}) noexcept {
    if (lane.block_muted || !lane.instance) {
        std::ranges::fill(left, 0.f);
        std::ranges::fill(right, 0.f);
        return true;
    }
    const auto lanes = lanes_of(automation, lane);
    bool started = first != lane.next;
    if (started) lane.instance->reset();
    lane.next = first + left.size();
    const auto serial = notes ? notes->serial : 0;
    // A replaced device knows no notes. Before the delayed signal arrives there are none.
    const auto version = lane.version.load();
    bool chase = lane.note_input && (started || lane.primed_events != serial || lane.primed_version != version);
    lane.primed_events = serial;
    lane.primed_version = version;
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
        // Position zero holds until the signal arrives, so only its first value is due before that.
        const auto points = arrived || started ? automation_points(lanes, frame, arrived ? count : 1, std::exchange(started, false),
                                                                   work.parameters) : 0;
        const auto position = plan.timing.tick({frame});
        // Position zero repeats while the signal is on its way, and its notes are due once.
        const bool history = lane.note_input && (chase || (arrived && mixed == upstream));
        const auto events = !notes || !arrived ? 0 : note_events(*notes, frame, count, history, work.events);
        chase = false;
        lane.instance->process({frame, position, plan.timing.tempo_at(position), musical.meter.numerator,
                                musical.meter.denominator, plan.looping, work.deadline, &clock,
                                key_left.first(std::min(count, key_left.size())),
                                key_right.first(std::min(count, key_right.size())),
                                std::span<const ProcessorParameter>(work.parameters).first(points), history},
                               std::span<const ProcessorEvent>(work.events).first(events), left.first(count), right.first(count));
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

inline constexpr std::uint64_t control_event_frames = 128;
inline constexpr std::size_t max_control_events = 1'000'000;

ProcessorEvent control_event(unsigned id, int value) {
    if (id == control_pitch_bend)
        return {0, 0, static_cast<unsigned>(value + pitch_bend_limit), 0, false, ProcessorEventKind::pitch_bend};
    return {0, id == control_pressure ? 0 : id, static_cast<unsigned>(value), 0, false,
            id == control_pressure ? ProcessorEventKind::pressure : ProcessorEventKind::controller};
}
unsigned control_of(const ProcessorEvent& event) noexcept {
    return event.kind == ProcessorEventKind::pitch_bend ? control_pitch_bend
         : event.kind == ProcessorEventKind::pressure ? control_pressure : event.pitch;
}
// Adds the MIDI controls of a track's sources to its events. Moving values are sent every control_event_frames.
void prepare_controls(ProcessorTrack& track, const TempoIndex& timing, std::span<const SourceOccurrence> placements,
                      std::uint64_t end, std::size_t& total, std::stop_token stop) {
    std::set<unsigned> used;
    for (const auto& item : placements)
        for (const auto& lane : item.source->controls) used.insert(lane.control);
    if (used.size() > MixScratch::control_capacity)
        throw RenderLimitError("midiControls", std::to_string(used.size()), std::to_string(MixScratch::control_capacity));
    for (const auto id : used) {
        std::vector<ProcessorTrack::Event> values;
        std::vector<const SourceOccurrence*> ordered;
        for (const auto& item : placements) ordered.push_back(&item);
        std::ranges::stable_sort(ordered, {}, [](const SourceOccurrence* item) { return item->start; });
        const auto send = [&](std::uint64_t frame, int value) {
            if (++total > max_control_events)
                throw RenderLimitError("controlEvents", std::to_string(total), std::to_string(max_control_events));
            values.push_back({frame, control_event(id, value)});
        };
        for (std::size_t idx = 0; idx < ordered.size(); ++idx) {
            const auto* item = ordered[idx];
            check_audio_stop(stop);
            const auto begin = timing.frame(item->start).value;
            if (begin >= end) break;
            // A later placement takes over from an earlier one that is still sounding.
            while (!values.empty() && values.back().frame >= begin) values.pop_back();
            const auto* lane = find_control(*item->source, id);
            if (!lane) {
                if (const auto rest = control_rest(id)) send(begin, *rest);
                continue;
            }
            const auto curve = resolve_points(timing, lane->points, item->start);
            const auto at = [&](std::uint64_t frame) { return static_cast<int>(std::lround(curve.at(frame))); };
            auto last = at(begin);
            send(begin, last);
            const auto step = [&](std::uint64_t frame) {
                if (frame <= begin || frame >= end) return;
                if (const auto value = at(frame); value != last) send(frame, last = value);
            };
            for (std::size_t i = 0; i < curve.frames.size(); ++i) {
                step(curve.frames[i]);
                if (i + 1 == curve.frames.size() || curve.values[i] == curve.values[i + 1]) continue;
                for (auto frame = curve.frames[i] + control_event_frames; frame < curve.frames[i + 1]; frame += control_event_frames)
                    step(frame);
            }
            // Match NoteExpression::release for prepared notes: lift a held sustain pedal at the end of its source.
            if (id == control_sustain && last >= 64) {
                const auto item_end = timing.frame({item->start.value + item->source->length.value}).value;
                const bool covered_by_next = idx + 1 < ordered.size() &&
                    timing.frame(ordered[idx + 1]->start).value <= item_end;
                if (!covered_by_next && item_end > begin && item_end < end) send(item_end, 0);
            }
        }
        track.events.insert(track.events.end(), values.begin(), values.end());
    }
}

void prepare_processor(PlaybackPlan& plan, const InstrumentProvider& provider, const DeviceState& state,
                       const Project& project, TrackId id, std::span<const SourceOccurrence> placements,
                       std::size_t limit, bool looping, bool offline, std::stop_token stop, ProcessorDomain* domain,
                       std::optional<std::pair<std::uint64_t, std::uint64_t>> active_frames,
                       std::span<const ProcessorBinding> bindings, std::uint64_t last_frame) {
    if (plan.processors.size() >= playback_max_processor_tracks)
        throw RenderLimitError("processorTracks", std::to_string(plan.processors.size() + 1),
                               std::to_string(playback_max_processor_tracks));
    if (plan.tracks.size() == playback_max_tracks)
        throw RenderLimitError("tracks", std::to_string(plan.tracks.size() + 1), std::to_string(playback_max_tracks));
    ProcessorTrack track;
    track.channel = static_cast<std::uint16_t>(plan.tracks.size());
    const auto frame = [&](Tick tick) { return plan.timing.frame(tick).value; };
    std::uint64_t max_placement_end = 0;
    for (const auto& [source, start] : placements) {
        const auto placement_end = std::min(frame({start.value + source->length.value}), last_frame);
        max_placement_end = std::max(max_placement_end, placement_end);
        for (const auto& note : source->notes) {
            check_audio_stop(stop);
            const auto& data = note.data;
            const auto begin = frame({start.value + data.start.value});
            const auto end = std::min(frame({start.value + data.start.value + data.duration.value}), last_frame);
            if (begin >= end) continue;
            if (active_frames && (begin < active_frames->first || begin >= active_frames->second)) continue;
            if (plan.voices.size() + plan.processor_notes >= limit)
                throw RenderLimitError("soundingOccurrences", std::to_string(plan.voices.size() + plan.processor_notes + 1),
                                       std::to_string(limit));
            const auto token = ++plan.processor_notes;
            track.events.push_back({begin, {0, data.pitch, data.velocity, token, true}, end});
            track.events.push_back({end, {0, data.pitch, 0, token, false}});
        }
    }
    if (track.events.empty()) return;
    const auto last_note = std::ranges::max(track.events, {}, &ProcessorTrack::Event::frame).frame;
    const auto control_limit = active_frames ? active_frames->second : (std::max(last_note, max_placement_end) + 1);
    prepare_controls(track, plan.timing, placements, control_limit, plan.control_events, stop);
    // Notes end first, then controls move, then notes start.
    const auto order = [](const ProcessorEvent& event) { return event.kind != ProcessorEventKind::note ? 1 : event.on ? 2 : 0; };
    std::ranges::stable_sort(track.events, [&](const auto& a, const auto& b) {
        check_audio_stop(stop);
        return std::tuple(a.frame, order(a.message), a.message.occurrence) <
               std::tuple(b.frame, order(b.message), b.message.occurrence);
    });
    // Extend release tail start to when the sustain pedal releases any waiting note.
    std::uint64_t last_release = last_note;
    {
        bool sustain_down = false;
        bool waiting_on_pedal = false;
        for (const auto& ev : track.events) {
            if (ev.message.kind == ProcessorEventKind::note) {
                if (!ev.message.on) {
                    if (sustain_down) waiting_on_pedal = true;
                    else last_release = std::max(last_release, ev.frame);
                }
            } else if (ev.message.kind == ProcessorEventKind::controller && ev.message.pitch == control_sustain) {
                const bool next_down = ev.message.velocity >= 64u;
                if (sustain_down && !next_down && waiting_on_pedal) {
                    last_release = std::max(last_release, ev.frame);
                    waiting_on_pedal = false;
                }
                sustain_down = next_down;
            }
        }
        if (waiting_on_pedal) last_release = std::max(last_release, track.events.back().frame);
    }
    if (track.events.size() > std::numeric_limits<std::uint32_t>::max()) throw Error(ErrorCode::limit, "Too many processor events");
    for (std::size_t i = 0; i < track.events.size(); ++i) {
        if (track.events[i].message.kind == ProcessorEventKind::note) continue;
        const auto control = control_of(track.events[i].message);
        auto found = std::ranges::find(track.controls, control, &ProcessorTrack::Control::id);
        if (found == track.controls.end()) found = track.controls.insert(found, {control, {}});
        found->events.push_back(static_cast<std::uint32_t>(i));
    }
    static std::atomic<std::uint64_t> serial{};
    track.serial = ++serial;
    constexpr auto capacity = MixScratch::event_capacity - MixScratch::control_capacity - MixScratch::held_capacity;
    for (auto i = capacity; i < track.events.size(); ++i)
        if (track.events[i].frame - track.events[i - capacity].frame < playback_block)
            throw RenderLimitError("blockEvents", std::to_string(capacity + 1), std::to_string(capacity));

    prepare_boundaries(plan, project, looping);
    check_audio_stop(stop);
    // An instrument without its audio still plays what it generates itself. The plan names the track.
    std::vector<ResolvedAudioAsset> audio;
    try {
        audio = resolve_device_audio(project, provider, state);
    } catch (const Error& error) {
        if (error.code != ErrorCode::missing) throw;
        plan.unavailable.push_back(id);
    }
    track.lane = activate_lane(id.value, {}, provider, state,
                               {plan.rate, playback_block, 2, offline, audio}, domain, stop, bindings);
    const ProcessorTiming timing{track.lane->latency, track.lane->tail};
    const auto max_tail = std::uint64_t(plan.rate) * provider.post_note_seconds;
    if (timing.latency > playback_block)
        throw RenderLimitError("processorLatency", std::to_string(timing.latency), std::to_string(playback_block));
    if (timing.tail < 0 || static_cast<std::uint64_t>(timing.tail) > max_tail)
        throw RenderLimitError("processorTail", std::to_string(timing.tail), std::to_string(max_tail));
    plan.frames = std::max(plan.frames, last_release + static_cast<std::uint64_t>(timing.tail));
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
        for (const auto& event : track.events)
            if (event.message.kind == ProcessorEventKind::note) edges.emplace_back(event.frame, event.message.on);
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

// ADR-065: gives a held note a number that stays the same when the schedule changes.
// False for the end of a note that the instrument does not hold.
bool hold_note(ProcessorLane& lane, const ProcessorTrack::Event& event, ProcessorEvent& message) noexcept {
    if (message.on) {
        // Every schedule stays within the capacity. A note beyond it would never end, so it does not start.
        if (lane.held_count == lane.held.size()) return false;
        const auto token = ++lane.tokens;
        lane.held[lane.held_count++] = {token, message.occurrence, event.frame, message.pitch, message.velocity};
        message.occurrence = token;
        return true;
    }
    const auto end = lane.held.begin() + static_cast<std::ptrdiff_t>(lane.held_count);
    const auto found = std::find_if(lane.held.begin(), end, [&](const auto& note) { return note.occurrence == message.occurrence; });
    if (found == end) return false;
    message.occurrence = found->token;
    *found = lane.held[--lane.held_count];
    return true;
}

// Matches the held notes with the schedule that takes over at `frame`: same pitch, same start and still sounding.
// Writes an end for each one that is gone and returns how many. A changed velocity does not restart a note.
std::size_t carry_notes(ProcessorLane& lane, const ProcessorTrack& track, std::uint64_t frame,
                        std::span<ProcessorEvent> events) noexcept {
    const auto held = lane.held;
    const auto count = std::exchange(lane.held_count, 0);
    std::array<bool, playback_max_simultaneous> carried{};
    for (const bool exact : {true, false}) {
        for (std::size_t i = 0; i < count; ++i) {
            if (carried[i]) continue;
            const auto& note = held[i];
            for (auto event = std::ranges::lower_bound(track.events, note.begin, {}, &ProcessorTrack::Event::frame);
                 event != track.events.end() && event->frame == note.begin; ++event) {
                const auto& message = event->message;
                if (message.kind != ProcessorEventKind::note || !message.on || message.pitch != note.pitch || event->until < frame ||
                    (exact && message.velocity != note.velocity)) continue;
                const auto kept = std::span(lane.held).first(lane.held_count);
                if (std::ranges::find(kept, message.occurrence, &ProcessorLane::HeldNote::occurrence) != kept.end()) continue;
                lane.held[lane.held_count] = note;
                lane.held[lane.held_count++].occurrence = message.occurrence;
                carried[i] = true;
                break;
            }
        }
    }
    std::size_t ended = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (!carried[i]) events[ended++] = {0, held[i].pitch, 0, held[i].token, false};
    return ended;
}

bool process_track(const PlaybackPlan& plan, const ProcessorTrack& track, std::span<const ParameterAutomation> automation, std::uint64_t first,
                   std::span<float> left, std::span<float> right, MixNodeScratch& work) noexcept {
    auto& lane = *track.lane;
    if (lane.block_muted || !lane.instance) {
        std::ranges::fill(left, 0.f);
        std::ranges::fill(right, 0.f);
        return true;
    }
    const PlanClock clock(plan.timing);
    const auto lanes = lanes_of(automation, lane);
    bool started = false;   // The next part is the first that the device plays from here.
    std::size_t chased = 0; // Events already at the front of the scratch list.
    const auto run = [&](std::uint64_t frame, std::span<float> l, std::span<float> r) {
        auto event = std::ranges::lower_bound(track.events, frame, {}, &ProcessorTrack::Event::frame);
        while (!l.empty()) {
            const auto boundary = std::ranges::upper_bound(plan.boundaries, frame, {}, &MusicalBoundary::frame);
            const auto& musical = *std::prev(boundary);
            const auto count = boundary == plan.boundaries.end() ? l.size() :
                std::min(l.size(), static_cast<std::size_t>(boundary->frame - frame));
            auto n = std::exchange(chased, 0);
            for (; event != track.events.end() && event->frame < frame + count; ++event) {
                work.events[n] = event->message;
                if (lane.keeps_notes && event->message.kind == ProcessorEventKind::note &&
                    !hold_note(lane, *event, work.events[n])) continue;
                if (event->message.kind != ProcessorEventKind::note) lane.sent_controls.set(control_of(event->message));
                work.events[n++].offset = static_cast<unsigned>(event->frame - frame);
            }
            const auto points = automation_points(lanes, frame, count, std::exchange(started, false), work.parameters);
            const auto position = plan.timing.tick({frame});
            lane.instance->process({frame, position, plan.timing.tempo_at(position), musical.meter.numerator,
                                    musical.meter.denominator, plan.looping, work.deadline, &clock, {}, {},
                                    std::span<const ProcessorParameter>(work.parameters).first(points)},
                                   std::span(work.events).first(n), l.first(count), r.first(count));
            frame += count;
            l = l.subspan(count);
            r = r.subspan(count);
        }
    };
    // Values the controls have before `frame`, for a device that starts there or played another schedule.
    const auto chase = [&](std::uint64_t frame) {
        const auto rest = [&](unsigned id) {
            if (const auto value = control_rest(id); value && lane.sent_controls.test(id)) work.events[chased++] = control_event(id, *value);
        };
        for (const auto& control : track.controls) {
            const auto next = std::ranges::lower_bound(control.events, frame, {}, [&](std::uint32_t i) { return track.events[i].frame; });
            if (next == control.events.begin()) rest(control.id);
            else {
                work.events[chased++] = track.events[*std::prev(next)].message;
                lane.sent_controls.set(control.id);
            }
        }
        for (unsigned id = 0; id < lane.sent_controls.size() && chased < MixScratch::control_capacity + MixScratch::held_capacity; ++id)
            if (lane.sent_controls.test(id) && std::ranges::find(track.controls, id, &ProcessorTrack::Control::id) == track.controls.end())
                rest(id);
        lane.primed_events = track.serial;
    };
    const auto version = lane.version.load();
    if (lane.primed_version != version) lane.sent_controls.reset();
    if (first != lane.next || lane.primed_version != version) {
        lane.primed_version = version;
        lane.instance->reset();
        lane.held_count = 0;
        started = true;
        chase(first);
        if (lane.latency) {
            std::array<float, playback_block> discard_l{}, discard_r{};
            run(first, std::span(discard_l).first(lane.latency), std::span(discard_r).first(lane.latency));
        }
    }
    if (lane.primed_events != track.serial) {
        // The same device at the same position with another schedule: keep the notes both have.
        if (lane.keeps_notes) chased = carry_notes(lane, track, first + lane.latency, work.events);
        chase(first + lane.latency);
    }
    run(first + lane.latency, left, right);
    lane.next = first + left.size();
    lane.observe();
    return !lane.instance->timing_changed();
}

} // namespace
} // namespace kj
