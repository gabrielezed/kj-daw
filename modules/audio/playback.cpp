#include <kj/live_monitor.hpp>
#include <kj/playback.hpp>
#include <kj/mix_graph.hpp>
#include <kj/mix_pool.hpp>
#include <kj/render.hpp>
#include "stretch.hpp"
#include "expression.hpp"
#include "mix_worker.hpp"
#include "occurrences.hpp"
#include "processor_track.hpp"
#include "subnormal.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <map>
#include <numbers>
#include <queue>
#include <ranges>
#include <set>
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace kj {

struct MixWorkspace {
    std::vector<std::uint16_t> first, active, next;
    std::vector<std::uint32_t> voice;
    std::vector<StereoBlock> buses;
    // One block per output port: each summing input has its own storage.
    std::vector<StereoBlock> contributions;
    std::vector<std::uint8_t> port_active;
    std::vector<std::uint8_t> node_active;
    std::vector<std::uint8_t> node_valid;
    std::vector<MixNodeScratch> workers;
    std::size_t event_capacity{};
    std::size_t parameter_capacity{};
    std::size_t active_count{};
    std::uint64_t schedule_work{};
    std::uint64_t monitored{}, watched{};
};

namespace {

PreparedInstrument prepare_instrument(const InstrumentProvider& provider, const DeviceState& state,
                                      unsigned rate, const Project* project) {
    if (provider.prepare) return provider.prepare(state, rate);
    std::array<ResolvedAudioAsset, device_max_audio_bindings> resources{};
    std::size_t count = 0;
    for (const auto& descriptor : provider.audio_bindings) {
        const auto id = bound_audio_asset(state, descriptor.id);
        if (id.value == 0 && !descriptor.required) continue;
        const auto* asset = project ? find_asset(*project, id) : nullptr;
        if (!asset || !asset->content || asset->metadata.channels > descriptor.max_channels)
            throw Error(ErrorCode::missing, "Assign or restore audio for " + std::string(descriptor.label));
        resources[count++] = {descriptor.id, asset->metadata.rate, asset->metadata.channels,
                               asset->content->resident_samples(), asset->content};
    }
    return provider.prepare_with_audio(state, rate, std::span(resources).first(count));
}

} // namespace

bool same_audio_bindings(const Project& earlier, const Project& current) noexcept {
    // Called after comparing device states at the same track identities.
    for (const auto& track : current.tracks) {
        for (const auto& region : track.regions) {
            const auto* prior = find_asset(earlier, region.asset);
            const auto* now = find_asset(current, region.asset);
            if (!prior || !now || prior->content != now->content) return false;
        }
        for (const auto& binding : track.instrument.audio_bindings) {
            const auto* prior = find_asset(earlier, binding.asset);
            const auto* now = find_asset(current, binding.asset);
            if (!prior || !now || prior->content != now->content) return false;
        }
    }
    return true;
}

namespace {
template<class Owner>
bool same_lanes(const Project& earlier, const Project& current, const std::vector<Owner>& a, const std::vector<Owner>& b,
                const std::function<bool(std::uint64_t, SlotId)>& settled) {
    const auto same_audio = [&](const DeviceState& state) {
        return std::ranges::all_of(state.audio_bindings, [&](const DeviceAudioBinding& binding) {
            const auto *prior = find_asset(earlier, binding.asset), *now = find_asset(current, binding.asset);
            return prior && now && prior->content == now->content;
        });
    };
    const auto active = [](const Insert& slot) { return !slot.bypass && !slot.state.type.empty(); };
    return std::ranges::equal(a, b, [&](const Owner& x, const Owner& y) {
        return x.id == y.id && std::ranges::equal(x.inserts | std::views::filter(active), y.inserts | std::views::filter(active),
            [&](const Insert& p, const Insert& q) {
                if (p.id != q.id || p.state.type != q.state.type || p.notes != q.notes) return false;
                return (p.state == q.state && same_audio(q.state)) || (settled && settled(y.id.value, q.id));
            });
    });
}
}

bool same_effect_lanes(const Project& earlier, const Project& current, const std::function<bool(std::uint64_t, SlotId)>& settled) {
    struct Master { TrackId id; // Zero is the master.
                     const std::vector<Insert>& inserts; };
    return same_lanes(earlier, current, earlier.tracks, current.tracks, settled) && same_lanes(earlier, current, earlier.groups, current.groups, settled) &&
           same_lanes(earlier, current, std::vector<Master>{{{}, earlier.master_inserts}}, std::vector<Master>{{{}, current.master_inserts}}, settled);
}

bool same_instrument_automation(const Track& earlier, const Track& current, const DeviceCatalog& devices) {
    const auto* provider = devices.resolve(current.instrument);
    if (provider && provider->create_processor) return true;
    const auto driven = std::views::filter([](const Automation& lane) { return !instrument_parameter(lane).empty(); });
    return std::ranges::equal(earlier.automation | driven, current.automation | driven);
}

bool keeps_automation(const MixPlan& mix, const Project& project, const ProcessorLane* only) {
    const auto automation = [&](std::uint64_t owner) -> const std::vector<Automation>* {
        if (!owner) return &project.master_automation;
        for (const auto& track : project.tracks) if (track.id.value == owner) return &track.automation;
        for (const auto& group : project.groups) if (group.id.value == owner) return &group.automation;
        return nullptr;
    };
    const auto kept = [&](const ParameterAutomation& driven) {
        if (only && driven.lane != only) return true;
        const auto* lanes = automation(driven.lane->owner);
        return lanes && std::ranges::any_of(*lanes, [&](const Automation& lane) {
            return lane.slot == driven.lane->slot &&
                   (lane.slot.value ? std::string_view(lane.parameter) : instrument_parameter(lane)) == driven.parameter;
        });
    };
    return std::ranges::all_of(mix.parameters, kept) && std::ranges::all_of(mix.points, kept);
}

bool uses_processor_effects(const Project& project, const DeviceCatalog& devices) {
    const auto chain = [&](const std::vector<Insert>& slots) {
        return std::ranges::any_of(slots, [&](const Insert& slot) {
            return !slot.bypass && !slot.state.type.empty() && devices.processor_effect(slot.type);
        });
    };
    return std::ranges::any_of(project.tracks, [&](const Track& track) { return chain(track.inserts); }) ||
           std::ranges::any_of(project.groups, [&](const Group& group) { return chain(group.inserts); }) ||
           chain(project.master_inserts);
}

namespace {
// What the pieces of a cut item play together, and where the piece ends that another one follows.
struct UncutWindow {
    Tick start;
    std::uint64_t offset{}, frames{};
    std::optional<Tick> next{};
};

// Pieces of one recording that still follow each other play on one clock. At another sample rate each piece would
// otherwise start on a frame of its own, with a click at the cut.
std::map<AudioRegionId, UncutWindow> uncut_windows(const Project& project, const Track& track, unsigned rate) {
    std::map<AudioRegionId, UncutWindow> windows;
    if (track.regions.size() < 2) return windows;
    std::vector<const AudioRegion*> pieces;
    for (const auto& region : track.regions)
        if (region.stretch == unit_stretch && !region.pitch && find_asset(project, region.asset)->metadata.rate != rate) pieces.push_back(&region);
    std::ranges::sort(pieces, {}, [](const AudioRegion* piece) { return std::pair(piece->asset, piece->start); });
    std::map<unsigned, TempoIndex> clocks;
    for (std::size_t first = 0; first < pieces.size();) {
        const auto& clock = clocks.try_emplace(find_asset(project, pieces[first]->asset)->metadata.rate, project.tempos,
                                               find_asset(project, pieces[first]->asset)->metadata.rate).first->second;
        const auto follows = [&](const AudioRegion& a, const AudioRegion& b) {
            return a.asset == b.asset && a.reversed == b.reversed && !a.fade_out && !b.fade_in &&
                   (a.reversed ? a.offset == b.offset + b.frames : b.offset == a.offset + a.frames) &&
                   clock.frame(b.start).value == clock.frame(a.start).value + a.frames;
        };
        auto last = first + 1;
        auto frames = pieces[first]->frames;
        while (last < pieces.size() && follows(*pieces[last - 1], *pieces[last])) frames += pieces[last++]->frames;
        if (last - first > 1)
            for (auto i = first; i < last; ++i)
                windows[pieces[i]->id] = {pieces[first]->start, pieces[pieces[first]->reversed ? last - 1 : first]->offset, frames,
                                          i + 1 < last ? std::optional(pieces[i + 1]->start) : std::nullopt};
        first = last;
    }
    return windows;
}
} // namespace

Tick playback_extent(const Project& project) {
    Tick extent{};
    const TempoIndex clock(project.tempos, 192000);
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions) {
            const auto& meta = find_asset(project, region.asset)->metadata;
            const auto end = clock.frame(region.start).value + (played_frames(region) * 192000 + meta.rate - 1) / meta.rate;
            auto tick = clock.tick({end});
            if (clock.frame(tick).value < end && tick.value < max_tick) ++tick.value;
            extent = std::max(extent, tick);
        }
    for (const auto& track : project.tracks)
        for (const auto& clip : track.clips)
            extent.value = std::max(extent.value, clip.start.value + clip.length.value);
    for (const auto& placement : project.pattern_placements)
        if (const auto* pattern = find_pattern(project, placement.pattern))
            extent.value = std::max(extent.value, placement.start.value + pattern->length.value);
    return extent;
}

LoopTempo pattern_loop_tempo(const Project& project, PatternId id, Tick playhead, std::optional<unsigned> chosen) {
    const auto* pattern = find_pattern(project, id);
    std::optional<Tick> first, under;
    const auto earliest = [](std::optional<Tick>& found, Tick start) { found = std::min(found.value_or(start), start); };
    if (pattern)
        for (const auto& placement : project.pattern_placements) {
            if (placement.pattern != id) continue;
            earliest(first, placement.start);
            if (placement.start <= playhead && playhead.value < placement.start.value + pattern->length.value)
                earliest(under, placement.start);
        }
    const auto place = under ? playhead : first.value_or(Tick{});
    const auto next = std::ranges::upper_bound(project.tempos, place, {}, &TempoPoint::start);
    const auto ramped = std::prev(next)->ramp && next != project.tempos.end();
    return {chosen.value_or(tempo_at(project.tempos, ramped ? under.value_or(place) : place)),
            MeterIndex(project.meters).position(place).meter,
            chosen ? LoopTempoSource::chosen : under ? LoopTempoSource::playhead :
            first ? LoopTempoSource::placement : LoopTempoSource::initial};
}

static PlaybackPlan prepare_schedule(const Project& project, unsigned rate, const DeviceCatalog& devices,
                                     std::stop_token stop, const Pattern* preview, std::size_t sounding_limit, bool offline,
                                     ProcessorDomain* domain, std::optional<std::pair<Tick, Tick>> window = std::nullopt,
                                     std::span<const ProcessorBinding> bindings = {},
                                     std::optional<Tick> until = std::nullopt, const LoopTempo& loop = {},
                                     std::optional<Tick> at_least = std::nullopt, bool live = false, TrackId monitored = {}) {
    check_audio_stop(stop);
    const TempoPoint held{{1}, {}, loop.milli_bpm};
    const auto tempos = preview ? std::span{&held, 1} : std::span{project.tempos};
    PlaybackPlan plan{rate, TempoIndex{tempos, rate}, preview ? preview->length : playback_extent(project),
                      0, {}, {}, {}};
    // Computed off the audio thread so clock routing can retain an unchanged
    // tempo map across note, mix and device graph publications.
    plan.clock_tempo_signature = 14695981039346656037ull;
    for (const auto& point : tempos) {
        const auto mix = [&](std::uint64_t value) {
            plan.clock_tempo_signature ^= value;
            plan.clock_tempo_signature *= 1099511628211ull;
        };
        mix(static_cast<std::uint64_t>(point.start.value));
        mix(point.milli_bpm);
        mix(point.ramp ? 1u : 0u);
    }
    if (preview) {
        plan.looping = true;
        plan.boundaries.push_back({0, loop.milli_bpm, loop.meter});
    }
    plan.effects = devices.effects();
    plan.runs_bypassed = !offline;
    plan.historical_type = devices.historical().type;
    plan.default_type = devices.default_type();
    plan.historical_scale = devices.historical().live_scale;
    const auto frame = [&](Tick tick) { return plan.timing.frame(tick).value; };
    if (until) plan.length = std::min(plan.length, *until);
    if (at_least) plan.length = std::max(plan.length, *at_least);
    plan.frames = frame(plan.length);
    const auto last_frame = until ? plan.frames : std::numeric_limits<std::uint64_t>::max();
    std::optional<std::pair<std::uint64_t, std::uint64_t>> active_frames;
    if (window && !preview) {
        const auto win_start = frame(window->first);
        const auto win_end = frame(window->second);
        const auto max_pre = std::uint64_t{rate} * render_max_preroll_seconds;
        active_frames = {win_start > max_pre ? win_start - max_pre : 0, win_end};
    }
    const auto schedule = source_occurrences(project, playback_max_occurrences, stop, preview);
    // Summed serial insert tail per track that reaches the mix, in project track order.
    std::vector<std::pair<const Track*, std::uint64_t>> track_tails;
    std::size_t modulation_cells{};
    std::set<TrackId> carriers; // Tracks that others play through have a channel even without material.
    for (const auto& track : project.tracks) if (plays_into_parent(track)) carriers.insert(track.parent);
    for (const auto& track : project.tracks) {
        check_audio_stop(stop);
        const auto channel = plan.tracks.size();
        const auto prepare_notes = [&] {
            const auto placements = schedule.find(track.id);
            if (placements == schedule.end() || audio_only(track.instrument)) return;
            const auto* provider = devices.resolve(track.instrument);
            if (!provider) {
                plan.unavailable.push_back(track.id);
                return;
            }
            if (provider->create_processor) {
                prepare_processor(plan, *provider, devices.effective(track.instrument), project, track.id,
                                  placements->second, sounding_limit, preview != nullptr, offline, stop, domain, active_frames, bindings,
                                  last_frame);
                return;
            }
            std::optional<NoteExpression> expression;
            try {
                expression.emplace(plan, track, *provider, devices.effective(track.instrument), modulation_cells,
                                   [&](const DeviceState& state) { return prepare_instrument(*provider, state, rate, &project); });
            } catch (const Error& error) {
                if (error.code != ErrorCode::missing) throw;
                plan.unavailable.push_back(track.id);
                return;
            }
            check_audio_stop(stop);
            const auto initial = plan.voices.size();
            const auto max_post = std::uint64_t(rate) * provider->post_note_seconds;
            for (const auto& [source, start] : placements->second) {
                check_audio_stop(stop);
                expression->enter(*source, start);
                for (const auto& note : source->notes) {
                    check_audio_stop(stop);
                    const auto& data = note.data;
                    const auto begin = frame({start.value + data.start.value});
                    auto end = frame({start.value + data.start.value + data.duration.value});
                    if (begin == end || begin >= last_frame) continue;
                    end = std::min(expression->release(data, end), last_frame);
                    if (active_frames && (begin >= active_frames->second || end + max_post <= active_frames->first)) continue;
                    auto prepared = expression->instrument(begin).note({rate, data.pitch, data.velocity, end - begin,
                                                                              expression->modulation(begin)});
                    if (!prepared.frames) continue;
                    if (prepared.frames > end - begin + max_post)
                        throw RenderLimitError("noteTailFrames", std::to_string(prepared.frames),
                                               std::to_string(end - begin + max_post));
                    if (active_frames && begin + prepared.frames <= active_frames->first) continue;
                    if (plan.voices.size() + plan.processor_notes == sounding_limit)
                        throw RenderLimitError("soundingOccurrences", std::to_string(plan.voices.size() + plan.processor_notes + 1),
                                               std::to_string(sounding_limit));
                    if (plan.tracks.size() == playback_max_tracks)
                        throw RenderLimitError("tracks", std::to_string(plan.tracks.size() + 1),
                                               std::to_string(playback_max_tracks));
                    const auto tail = begin + prepared.frames;
                    plan.frames = std::max(plan.frames, tail);
                    const auto mono_scale = provider->id == plan.historical_type ? plan.historical_scale : 1.0f;
                    const auto slot = static_cast<std::uint16_t>(plan.tracks.size());
                    if (prepared.stereo() && (plan.stereo_channels.empty() || plan.stereo_channels.back() != slot))
                        plan.stereo_channels.push_back(slot);
                    plan.voices.push_back({begin, end, tail, std::move(prepared),
                        slot, mono_scale});
                }
            }
            if (plan.voices.size() != initial) plan.tracks.push_back(track.id);
        };
        prepare_notes();
        if (!offline && !live && !track.midi_output.device.empty()) {
            const auto placed = schedule.find(track.id);
            if (placed != schedule.end()) {
                prepare_note_feed(plan, track.id, placed->second, active_frames, last_frame, stop);
                auto& part = plan.external.emplace_back();
                part.id = track.id;
                auto& sequence = part.sequence;
                sequence.events = plan.note_feeds.back().events;
                std::size_t controls{};
                prepare_controls(sequence, plan.timing, placed->second, plan.frames + 1, controls, stop);
                std::ranges::stable_sort(sequence.events, {}, [](const auto& event) {
                    const auto& m = event.message;
                    return std::pair(event.frame, m.kind != ProcessorEventKind::note ? 1 : m.on ? 2 : 0);
                });
                // Compare content across plan replacements without walking notes on the audio thread.
                auto& hash = part.fingerprint;
                const auto include = [&](std::uint64_t word) { hash = (hash ^ word) * 1099511628211ULL; };
                for (std::size_t i = 0; i < sequence.events.size(); ++i) {
                    const auto& event = sequence.events[i];
                    const auto& m = event.message;
                    include(event.frame);
                    include(static_cast<unsigned>(m.kind));
                    include(m.on);
                    include(m.pitch);
                    include(m.velocity);
                    if (m.kind == ProcessorEventKind::note) continue;
                    const auto key = control_of(m);
                    auto it = std::ranges::find(sequence.controls, key, &ProcessorTrack::Control::id);
                    if (it == sequence.controls.end()) it = sequence.controls.insert(it, {key, {}});
                    it->events.push_back(static_cast<std::uint32_t>(i));
                }
            }
        }
        if (live && track.input.first) {
            if (channel >= playback_max_tracks)
                throw RenderLimitError("tracks", std::to_string(channel + 1), std::to_string(playback_max_tracks));
            const auto place = static_cast<std::uint16_t>(channel);
            plan.tracks.push_back(track.id);
            plan.stereo_channels.push_back(place);
            plan.inputs.push_back({place, track.input.first - 1, track.input.channels});
        }
        if ((track.id == monitored || carriers.contains(track.id)) && channel == plan.tracks.size()) {
            if (channel >= playback_max_tracks)
                throw RenderLimitError("tracks", std::to_string(channel + 1), std::to_string(playback_max_tracks));
            plan.tracks.push_back(track.id);
        }
        // A MIDI take needs a stereo channel before its first clip or pattern lane exists.
        if (track.id == monitored && (plan.stereo_channels.empty() || plan.stereo_channels.back() != channel))
            plan.stereo_channels.push_back(static_cast<std::uint16_t>(channel));
        const auto effects = [&] {
            if (plan.tracks.empty() || plan.tracks.back() != track.id) return;
            std::uint64_t chain{};
            prepare_effects(plan, project, track.id.value, track.inserts, track.effects_bypass, devices, preview != nullptr, offline, stop,
                            domain, chain, bindings);
            track_tails.emplace_back(&track, chain);
        };
        if (preview || track.regions.empty()) {
            effects();
            continue;
        }
        bool missing = false;
        const auto windows = uncut_windows(project, track, rate);
        for (const auto& region : track.regions) {
            const auto* media = find_asset(project, region.asset);
            if (!media->content) { missing = true; continue; }
            const auto begin = frame(region.start);
            const auto& meta = media->metadata;
            const auto whole = windows.find(region.id);
            const auto origin = whole == windows.end() ? begin : frame(whole->second.start);
            const auto extent = whole == windows.end() ? played_frames(region) : whole->second.frames;
            const auto end = std::min(whole != windows.end() && whole->second.next ? frame(*whole->second.next)
                                          : origin + (extent * rate + meta.rate - 1) / meta.rate, last_frame);
            if (begin >= last_frame) continue;
            if (active_frames && (begin >= active_frames->second || end <= active_frames->first)) continue;
            if (channel >= playback_max_tracks)
                throw RenderLimitError("tracks", std::to_string(channel + 1), std::to_string(playback_max_tracks));
            if (channel == plan.tracks.size()) plan.tracks.push_back(track.id);
            auto prepared = stretch_region(region, media->content, stop);
            const auto offset = prepared ? 0 : whole == windows.end() ? region.offset : whole->second.offset;
            plan.regions.push_back({media->content, begin, end, static_cast<std::uint16_t>(channel), offset, extent,
                                    region.fade_in, region.fade_out, region.muted ? 0.0f : linear_gain(region.gain) * linear_gain(region.take_gain),
                                    region.reversed, std::move(prepared), region.id, linear_gain(region.take_gain), region.muted, origin});
            plan.frames = std::max(plan.frames, end);
        }
        if (missing && (plan.unavailable.empty() || plan.unavailable.back() != track.id)) plan.unavailable.push_back(track.id);
        effects();
    }
    // ADR-031 tails: sum serial chains and take the maximum at each fan-in, like compensation.
    const auto cap = std::uint64_t{rate} * playback_effect_tail_seconds;
    std::uint64_t master_input{};
    std::map<TrackId, std::uint64_t> children;
    for (auto& [track, chain] : track_tails | std::views::reverse) { // Children first.
        if (const auto input = children.find(track->id); input != children.end()) chain += input->second;
        if (plays_into_parent(*track)) children[track->parent] = std::max(children[track->parent], chain);
    }
    for (const auto& [track, chain] : track_tails)
        if (!track->output.value) master_input = std::max(master_input, chain);
    for (const auto& group : project.groups) {
        std::uint64_t input{}, chain{};
        for (const auto& [track, tail] : track_tails)
            if (track->output == group.id || find_send(*track, group.id)) input = std::max(input, tail);
        prepare_effects(plan, project, group.id.value, group.inserts, group.effects_bypass, devices, preview != nullptr, offline, stop, domain, chain, bindings);
        master_input = std::max(master_input, input + chain);
    }
    std::uint64_t master_chain{};
    prepare_effects(plan, project, 0, project.master_inserts, project.master_effects_bypass, devices, preview != nullptr, offline, stop, domain, master_chain, bindings);
    if (master_input + master_chain > cap) plan.effect_tail_truncated = true;
    plan.effect_tail = std::min(cap, master_input + master_chain);
    if (!plan.effect_lanes.empty()) plan.frames += plan.effect_tail;
    if (live) plan.frames = std::uint64_t{1} << 62;
    const auto feeds = [&](std::uint64_t owner, const std::vector<Insert>& inserts) {
        for (const auto& insert : inserts) {
            const auto lane = std::ranges::find_if(plan.effect_lanes, [&](const auto& item) { return item->owner == owner && item->slot == insert.id; });
            if (lane == plan.effect_lanes.end() || !(*lane)->note_input) continue;
            const auto source = insert.notes.value ? insert.notes : TrackId{owner};
            const auto placements = schedule.find(source);
            if (placements == schedule.end() || std::ranges::find(plan.note_feeds, source, &NoteFeed::track) != plan.note_feeds.end()) continue;
            prepare_note_feed(plan, source, placements->second, active_frames, last_frame, stop);
        }
    };
    for (const auto& track : project.tracks) feeds(track.id.value, track.inserts);
    for (const auto& group : project.groups) feeds(group.id.value, group.inserts);
    feeds(0, project.master_inserts);
    std::stable_sort(plan.voices.begin(), plan.voices.end(), [&stop](const auto& a, const auto& b) {
        check_audio_stop(stop);
        return a.begin < b.begin;
    });
    std::priority_queue<std::uint64_t, std::vector<std::uint64_t>, std::greater<>> active;
    for (const auto& voice : plan.voices) {
        check_audio_stop(stop);
        while (!active.empty() && active.top() <= voice.begin) active.pop();
        if (active.size() == playback_max_simultaneous)
            throw RenderLimitError("simultaneousVoices", std::to_string(active.size() + 1),
                                   std::to_string(playback_max_simultaneous));
        active.push(voice.tail_end);
    }
    check_combined_polyphony(plan, stop);
    plan.subtree_end.resize(2 * std::bit_ceil(plan.voices.size()), 0);
    const auto leaf = plan.subtree_end.size() / 2;
    for (std::size_t index = 0; index < plan.voices.size(); ++index)
        plan.subtree_end[leaf + index] = plan.voices[index].tail_end;
    for (auto node = leaf - 1; node > 0; --node)
        plan.subtree_end[node] = std::max(plan.subtree_end[node * 2], plan.subtree_end[node * 2 + 1]);
    check_audio_stop(stop);
    return plan;
}

namespace {
PlaybackPlan monitor_schedule(Project project, TrackId id, unsigned rate, const DeviceCatalog& devices,
                              ProcessorDomain* domain, std::stop_token stop) {
    project.pattern_placements.clear();
    for (auto& track : project.tracks) {
        track.clips.clear();
        track.regions.clear();
    }
    auto plan = prepare_schedule(project, rate, devices, stop, nullptr, playback_max_occurrences,
                                 false, domain, {}, {}, {}, {}, {}, false, id);
    plan.frames = std::uint64_t{rate} * 86400 * 365;
    return plan;
}
}

LiveMonitor::LiveMonitor(const Project& project, TrackId id, unsigned rate, const DeviceCatalog& devices,
                         ProcessorDomain* domain, std::stop_token stop)
    : plan(monitor_schedule(project, id, rate, devices, domain, stop)) {
    const auto found = std::ranges::find(project.tracks, id, &Track::id);
    if (found != project.tracks.end() && audio_only(found->instrument) && !found->midi_output.device.empty()) {
        channel = static_cast<std::uint16_t>(std::ranges::find(plan.tracks, id) - plan.tracks.begin());
        return; // Collect and record live events, with no internal voice or tail.
    }
    if (found == project.tracks.end() || audio_only(found->instrument))
        throw Error(ErrorCode::missing, "Choose an instrument to play this track");
    const auto* provider = devices.resolve(found->instrument);
    if (!provider) throw Error(ErrorCode::missing, "Instrument unavailable");
    const auto state = devices.effective(found->instrument);
    channel = static_cast<std::uint16_t>(std::ranges::find(plan.tracks, id) - plan.tracks.begin());
    if (provider->create_processor) {
        const auto audio = resolve_device_audio(project, *provider, state);
        processor = activate_lane(id.value, {}, *provider, state, {rate, playback_block, 2, false, audio}, domain, stop, {});
    } else {
        for (const auto& descriptor : provider->parameters)
            if (descriptor.response == ParameterResponse::bend_range)
                if (const auto* setting = device_value(state, descriptor.id))
                    bend_range = std::visit([](auto value) { return static_cast<float>(value); }, *setting);
        instrument = prepare_instrument(*provider, state, rate, &project);
    }
    mix = prepare_mix(project, plan, true);
    tail = plan.effect_tail + mix.latency + std::uint64_t{rate} * std::max(1u, provider->post_note_seconds);
}

void LiveMonitor::play(std::span<const ProcessorEvent> events, std::span<float> left, std::span<float> right) noexcept {
    std::size_t start{};
    const auto render_to = [&](std::size_t end) {
        if (start == end) return;
        for (auto& voice : voices) {
            if (!voice.token) continue;
            voice.point.ratio = ratio;
            voice.point.gain = volume * expression;
            const auto note = instrument.note({plan.rate, voice.pitch, voice.velocity, voice.held,
                                               {{}, voice.age, &voice.point}});
            note.add(voice.age, left.subspan(start, end-start), right.subspan(start, end-start));
            voice.age += end-start;
            voice.point.travel += static_cast<double>(end-start) * ratio;
            if (voice.age >= note.frames) voice = {};
        }
        start = end;
    };
    for (const auto& event : events) {
        render_to(event.offset);
        if (event.kind == ProcessorEventKind::note) {
            if (event.on) {
                auto slot = std::ranges::find(voices, 0ULL, &Voice::token);
                if (slot == voices.end()) slot = std::ranges::min_element(voices, {}, &Voice::held);
                *slot = {event.occurrence, 0, std::uint64_t{1} << 48, event.pitch, event.velocity};
            } else {
                for (auto& voice : voices) if (voice.token == event.occurrence) voice.held = voice.age;
            }
        } else if (event.kind == ProcessorEventKind::pitch_bend) {
            ratio = std::exp2((static_cast<float>(event.velocity) - 8192.f) * bend_range / (8192.f * 12));
        } else if (event.kind == ProcessorEventKind::controller) {
            const auto gain = static_cast<float>(event.velocity) / 127.f;
            if (event.pitch == 7) volume = gain * gain;
            if (event.pitch == 11) expression = gain * gain;
        }
    }
    render_to(left.size());
}

void LiveMonitor::render(LiveInputs& inputs, std::uint64_t us, MixScratch& work, std::span<float> left,
                         std::span<float> right, bool closing, bool dry_only) noexcept {
    const auto events = performance.collect(inputs, us, plan.rate, static_cast<unsigned>(left.size()), closing, target());
    if (!events.empty() || performance.held()) remaining = tail;
    if (!remaining) return;
    if (processor) processor->begin_block();
    auto pending = events;
    for (std::size_t at = 0; at < left.size();) {
        const auto n = std::min(playback_block, left.size()-at);
        std::size_t used{};
        while (!pending.empty() && pending.front().offset < at+n) {
            event_buffer[used] = pending.front();
            event_buffer[used++].offset -= static_cast<unsigned>(at);
            pending = pending.subspan(1);
        }
        StereoBlock dry{}, wet{};
        auto l = std::span(dry.left).first(n), r = std::span(dry.right).first(n);
        const auto block = std::span(event_buffer).first(used);
        if (processor) {
            if (processor->instance && !processor->block_muted)
                processor->instance->process({frame, plan.timing.tick({frame}), plan.timing.tempo_at(plan.timing.tick({frame})),
                    4, 4, false, work.deadline}, block, l, r);
        } else play(block, l, r);
        if (dry_only) {
            std::ranges::copy(l, left.subspan(at, n).begin());
            std::ranges::copy(r, right.subspan(at, n).begin());
            at += n;
            frame += n;
            continue;
        }
        work.live_left = l;
        work.live_right = r;
        work.live_channel = channel;
        if (!mix_stereo(plan, mix, frame, std::span(wet.left).first(n), std::span(wet.right).first(n), work))
            inputs.overload.store(true);
        work.live_left = {};
        work.live_right = {};
        for (std::size_t i = 0; i < n; ++i) {
            left[at+i] += right.empty() ? (wet.left[i]+wet.right[i])*0.5f : wet.left[i];
            if (!right.empty()) right[at+i] += wet.right[i];
        }
        at += n;
        frame += n;
    }
    if (processor) processor->end_block();
    remaining -= std::min<std::uint64_t>(remaining, left.size());
}

PlaybackPlan prepare_playback(const Project& project, unsigned rate, const DeviceCatalog& devices,
                              std::stop_token stop, bool offline, ProcessorDomain* domain,
                              std::span<const ProcessorBinding> bindings, std::optional<Tick> until, std::optional<Tick> at_least,
                              TrackId monitored) {
    validate(project);
    return prepare_schedule(project, rate, devices, stop, nullptr, playback_max_occurrences, offline, domain, {}, bindings,
                            until, {}, at_least, false, monitored);
}

PlaybackPlan prepare_live_inputs(const Project& project, unsigned rate, const DeviceCatalog& devices, std::stop_token stop,
                                 ProcessorDomain* domain, std::span<const ProcessorBinding> bindings) {
    validate(project);
    return prepare_schedule(project, rate, devices, stop, nullptr, playback_max_occurrences, false, domain, {}, bindings,
                            {}, {}, {}, true);
}

PlaybackPlan prepare_retained_render(const Project& project, unsigned rate, const DeviceCatalog& devices,
                                     std::stop_token stop, ProcessorDomain* domain,
                                     std::optional<std::pair<Tick, Tick>> window) {
    validate(project);
    return prepare_schedule(project, rate, devices, stop, nullptr, 8192, true, domain, window);
}

PlaybackPlan prepare_pattern_playback(const Project& project, PatternId id, const LoopTempo& loop, unsigned rate,
                                      const DeviceCatalog& devices, std::stop_token stop, ProcessorDomain* domain,
                                      std::span<const ProcessorBinding> bindings, TrackId monitored) {
    validate(project);
    const auto* pattern = find_pattern(project, id);
    if (!pattern) throw Error(ErrorCode::missing, "Pattern no longer exists");
    return prepare_schedule(project, rate, devices, stop, pattern, playback_max_occurrences, false, domain, {}, bindings, {}, loop, {}, false, monitored);
}

PreparedNote prepare_audition(const DeviceCatalog& devices, const DeviceState& state,
                              unsigned rate, unsigned pitch, unsigned velocity, const Project* project) {
    const auto* provider = devices.resolve(state);
    if (!provider || provider->create_processor || rate == 0) return {};
    const NoteRequest request{rate, pitch, velocity, rate / 6};
    const auto& historical = devices.historical();
    if (provider->id == historical.type && historical.audition_note) return historical.audition_note(request);
    auto note = prepare_instrument(*provider, devices.effective(state), rate, project).note(request);
    if (note.frames > request.held_frames + std::uint64_t(rate) * provider->post_note_seconds)
        throw Error(ErrorCode::limit, "Instrument audition exceeds its frame budget");
    return note;
}

PreparedNote prepare_asset_audition(const AudioAsset& asset, unsigned rate, const AssetAudition& request,
                                    const std::shared_ptr<DiskStream>& stream) {
    if (!asset.content) throw Error(ErrorCode::missing, "Restore the audio asset before auditioning");
    if (rate == 0) return {};
    const auto& media = asset.metadata;
    const auto part = request.part.value_or(FrameRange{0, media.frames});
    if (part.start >= part.end || part.end > media.frames) throw Error(ErrorCode::invalid, "The part to hear lies outside the audio asset");
    if (request.clicks && request.clicks->milli_bpm == 0) throw Error(ErrorCode::invalid, "Clicks need a tempo");
    struct Preview {
        double step, first_beat, beat; // Source frames
        std::uint64_t start, end;
        unsigned channels, beats_per_bar, rate;
    };
    static constexpr auto play = [](const Preview& preview, std::uint64_t offset, std::span<float> output, auto&& sample_at) noexcept {
        const auto mono = [&](std::uint64_t index) {
            return preview.channels == 1 ? sample_at(index, 0) : (sample_at(index, 0) + sample_at(index, 1)) * 0.5f;
        };
        for (std::size_t i = 0; i < output.size(); ++i) {
            const auto position = static_cast<double>(preview.start) + static_cast<double>(offset + i) * preview.step;
            if (position >= static_cast<double>(preview.end)) break;
            const auto first = static_cast<std::uint64_t>(position);
            const auto second = std::min(first + 1, preview.end - 1);
            auto sample = std::lerp(mono(first), mono(second), static_cast<float>(position - static_cast<double>(first)));
            if (preview.beat > 0) {
                const auto beats = (position - preview.first_beat) / preview.beat;
                const auto whole = std::floor(beats);
                const auto seconds = (beats - whole) * preview.beat / preview.rate;
                if (seconds < 0.04) {
                    // The first beat of a bar clicks higher and louder.
                    const auto bar = std::fmod(whole, preview.beats_per_bar) == 0;
                    sample += static_cast<float>((bar ? 0.5 : 0.32) * std::exp(-seconds * 110) *
                                                 std::sin(2 * std::numbers::pi * (bar ? 1760 : 1175) * seconds));
                }
            }
            output[i] += sample;
        }
    };
    const auto add = [](const Preview& preview, const void* owner, std::uint64_t offset, std::span<float> output) noexcept {
        const auto samples = static_cast<const AudioAssetContent*>(owner)->samples();
        play(preview, offset, output, [&](std::uint64_t frame, unsigned side) {
            return samples[static_cast<std::size_t>(frame) * preview.channels + side];
        });
    };
    const auto add_streamed = [](const Preview& preview, const void* owner, std::uint64_t offset, std::span<float> output) noexcept {
        play(preview, offset, output, DiskSamples(*static_cast<DiskStream*>(const_cast<void*>(owner))));
    };
    const auto length = part.end - part.start;
    const auto frames = (length * rate + media.rate - 1) / media.rate;
    Preview preview{static_cast<double>(media.rate) / rate, 0, 0, part.start, part.end, media.channels, 4, media.rate};
    if (request.clicks) {
        preview.first_beat = static_cast<double>(request.clicks->first_beat);
        preview.beat = 60'000.0 * media.rate / request.clicks->milli_bpm;
        preview.beats_per_bar = std::max(1u, request.clicks->beats_per_bar);
    }
    if (stream) return PreparedNote::make<Preview, +add_streamed>(frames, preview, stream);
    return PreparedNote::make<Preview, +add>(frames, preview, asset.content);
}

namespace {

void visit_voices(const PlaybackPlan& plan, std::uint64_t first, std::uint64_t last, bool reverse, auto&& use) noexcept {
    if (first >= last || plan.voices.empty()) return;
    const auto mix = [&](auto&& visit, std::size_t node, std::size_t start, std::size_t count) -> void {
        if (plan.subtree_end[node] <= first || start >= plan.voices.size() || plan.voices[start].begin >= last) return;
        if (count > 1) {
            const auto half = count / 2;
            if (reverse) {
                visit(visit, node * 2 + 1, start + half, half);
                visit(visit, node * 2, start, half);
            } else {
                visit(visit, node * 2, start, half);
                visit(visit, node * 2 + 1, start + half, half);
            }
            return;
        }
        use(start);
    };
    mix(mix, 1, 0, plan.subtree_end.size() / 2);
}

} // namespace

void process_playback(const PlaybackPlan& plan, std::uint64_t first, std::span<float> output) noexcept {
    std::ranges::fill(output, 0.0f);
    if (first >= plan.frames) return;
    const auto last = first + std::min<std::uint64_t>(output.size(), plan.frames - first);
    visit_voices(plan, first, last, false, [&](std::size_t index) {
        const auto& voice = plan.voices[index];
        const auto start = std::max(first, voice.begin);
        const auto finish = std::min(last, voice.tail_end);
        auto samples = output.subspan(static_cast<std::size_t>(start - first), static_cast<std::size_t>(finish - start));
        if (voice.mono_scale == 1) {
            voice.note.add(start - voice.begin, samples);
            return;
        }
        std::array<float, playback_block> scratch;
        for (std::size_t offset = 0; offset < samples.size();) {
            const auto count = std::min(scratch.size(), samples.size() - offset);
            auto block = std::span(scratch).first(count);
            std::ranges::fill(block, 0.0f);
            voice.note.add(start - voice.begin + offset, block);
            for (std::size_t i = 0; i < count; ++i) samples[offset + i] += block[i] * voice.mono_scale;
            offset += count;
        }
    });
    for (auto& sample : output) sample = std::clamp(sample, -1.0f, 1.0f);
}

float linear_gain(int gain) noexcept {
    return gain == silent_gain ? 0.0f : std::pow(10.0f, static_cast<float>(gain) / 2000.0f);
}

float AutomationCurve::at(std::uint64_t frame) const noexcept {
    if (frames.empty()) return 0;
    const auto next = std::ranges::upper_bound(frames, frame);
    if (next == frames.begin()) return values.front();
    if (next == frames.end()) return values.back();
    const auto i = static_cast<std::size_t>(next - frames.begin());
    auto t = static_cast<float>(frame - frames[i - 1]) / static_cast<float>(frames[i] - frames[i - 1]);
    if (!bends.empty()) t = static_cast<float>(automation_progress(bends[i - 1], t));
    return std::lerp(values[i - 1], values[i], t);
}

namespace {
// Interpolated centi-dB to a linear coefficient. At or below the silence value the gain is zero.
float curve_gain(float centi_db) noexcept {
    return centi_db <= static_cast<float>(silent_gain) + 0.5f ? 0.0f : std::pow(10.0f, centi_db / 2000.0f);
}

StereoLevel channel_level(float gain, float pan, bool stereo) noexcept {
    if (stereo) {
        const auto balance = pan / pan_limit;
        return {gain * std::min(1.0f, 1 - balance), gain * std::min(1.0f, 1 + balance)};
    }
    const auto angle = std::numbers::pi_v<float> * (pan + pan_limit) / (4 * pan_limit);
    return {pan >= pan_limit ? 0.0f : gain * std::cos(angle), pan <= -pan_limit ? 0.0f : gain * std::sin(angle)};
}

// The automation stage before the fader. The pan control belongs to the fader stage unless a curve drives it.
StereoLevel automation_level(const ChannelRoute& route, std::uint64_t frame) noexcept {
    const auto gain = route.gain_curve.empty() ? 1.0f : curve_gain(route.gain_curve.at(frame));
    if (route.pan_curve.empty()) return {gain, gain};
    return channel_level(gain, std::clamp(route.pan_curve.at(frame), -1000.0f, 1000.0f), route.stereo);
}

AutomationCurve resolve_curve(const PlaybackPlan& plan, const Automation& lane) { return resolve_points(plan.timing, lane.points); }

const Automation* find_lane(const std::vector<Automation>& lanes, std::string_view parameter) {
    const auto found = std::ranges::find_if(lanes, [&](const Automation& lane) { return lane.slot.value == 0 && lane.parameter == parameter; });
    return found == lanes.end() ? nullptr : &*found;
}

std::uint64_t behind(std::uint64_t frame, std::uint64_t delay) noexcept { return frame >= delay ? frame - delay : 0; }

// Before the fader, a mono track feeds both sides at the level its centred pan has, so that a send sounds the same on
// either side of a fader at 0 dB.
SendLevel resolve_send(const ChannelRoute& route, const SendRoute& send, int value) noexcept {
    if (!send.enabled) return {};
    const auto gain = linear_gain(value);
    if (!send.pre) return {gain, 0};
    return {0, route.silent ? 0 : channel_level(gain, 0, route.stereo).left};
}

// Records the delay ahead of each stage, starting from the chain input delay, and returns the
// chain's own latency. `heard` gives the delay of a key channel, which is already known.
std::uint64_t chain_latency(std::vector<EffectStage>& chain, std::vector<KeyFeed>& keys, const auto& heard,
                            std::uint64_t input = 0) noexcept {
    std::uint64_t total = 0;
    for (auto& stage : chain) {
        if (stage.key < keys.size() && keys[stage.key].source != no_delay_line) {
            auto& key = keys[stage.key];
            const auto lag = heard(key.source), here = input + total;
            key.wait = lag > here ? lag - here : 0;
            key.delay = here > lag ? here - lag : 0;
            total += key.wait;
        }
        stage.upstream = input + total;
        if (stage.lane) total += stage.lane->latency;
    }
    return total;
}

// ADR-031 serial plan: every track enters its chain at residual delay zero. Each group input edge is
// delayed up to the slowest of its main and send inputs, and each master input edge up to the slowest
// direct track or group path. The master chain then adds its own latency to give D.
void compensate(MixPlan& mix, CompensationPool* pool, bool switches) {
    const auto channels = mix.routes.size();
    const auto heard = [&](std::size_t node) {
        return node < channels ? mix.routes[node].chain_latency
                               : mix.groups[node - channels].input_latency + mix.groups[node - channels].chain_latency;
    };
    for (std::size_t i = 0; i < channels + mix.groups.size(); ++i) {
        const auto node = mix.order.empty() ? i : mix.order[i];
        if (node >= channels) {
            auto& group = mix.groups[node - channels];
            group.chain_latency = chain_latency(group.chain, mix.keys, heard, group.input_latency);
            continue;
        }
        auto& route = mix.routes[node];
        route.chain_latency = route.input_latency + chain_latency(route.chain, mix.keys, heard, route.input_latency);
        const auto feed = [&](std::size_t group) {
            if (group != max_groups) mix.groups[group].input_latency = std::max(mix.groups[group].input_latency, route.chain_latency);
        };
        if (route.parent == no_channel) feed(route.output);
        else mix.routes[route.parent].input_latency = std::max(mix.routes[route.parent].input_latency, route.chain_latency);
        for (const auto& send : route.sends) feed(send.group);
    }
    std::uint64_t master = 0;
    for (const auto& route : mix.routes)
        if (route.parent == no_channel && route.output == max_groups) master = std::max(master, route.chain_latency);
    for (const auto& group : mix.groups) master = std::max(master, group.input_latency + group.chain_latency);
    mix.master_input_latency = master;
    mix.master_chain_latency = chain_latency(mix.master_chain, mix.keys, heard, master);
    mix.latency = master + mix.master_chain_latency;
    if (mix.latency > playback_max_compensation_frames)
        throw RenderLimitError("compensationFrames", std::to_string(mix.latency),
                               std::to_string(playback_max_compensation_frames));
    if (mix.latency == 0) return;

    auto state = std::make_shared<Compensation>();
    std::uint64_t total = 0;
    const auto line = [&](std::uint64_t delay) {
        total += delay;
        if (total > playback_max_compensation_line_frames)
            throw RenderLimitError("compensationLineFrames", std::to_string(total),
                                   std::to_string(playback_max_compensation_line_frames));
        state->lines.push_back({delay, std::vector<float>(delay), std::vector<float>(delay)});
        return state->lines.size() - 1;
    };
    for (std::size_t channel = 0; channel < mix.routes.size(); ++channel) {
        auto& route = mix.routes[channel];
        if (route.input_latency) route.own_line = line(route.input_latency);
        route.output_delay = (route.parent != no_channel ? mix.routes[route.parent].input_latency : route.output == max_groups ? master : mix.groups[route.output].input_latency) - route.chain_latency;
        if (route.output_delay) route.output_line = line(route.output_delay);
        for (auto& send : route.sends) {
            send.delay = mix.groups[send.group].input_latency - route.chain_latency;
            if (send.delay) send.line = line(send.delay);
        }
        if (route.delayed()) mix.compensated_channels.push_back(static_cast<std::uint16_t>(channel));
    }
    for (auto& group : mix.groups) {
        group.output_delay = master - group.input_latency - group.chain_latency;
        if (group.output_delay) group.output_line = line(group.output_delay);
    }
    for (auto& key : mix.keys) {
        if (key.delay) key.delay_line = line(key.delay);
        if (key.wait) key.wait_line = line(key.wait);
    }
    // The dry side of every chain that a musician may switch while it plays, also of one that is on now: a line that is
    // already filled is what makes the switch seamless.
    std::uint64_t waiting = 0;
    const auto dry = [&](ChainSwitch& effects, std::uint64_t delay) {
        if (!switches || !delay) return;
        effects.line = state->lines.size();
        waiting += delay;
        state->lines.push_back({delay, std::vector<float>(delay), std::vector<float>(delay)});
    };
    for (auto& route : mix.routes) dry(route.effects, route.chain_latency - route.input_latency);
    for (auto& group : mix.groups) dry(group.effects, group.chain_latency);
    dry(mix.master_effects, mix.master_chain_latency);
    if (pool) {
        const auto bytes = (total + waiting) * 2 * sizeof(float);
        if (!pool->reserve(bytes))
            throw RenderLimitError("compensationPoolBytes", std::to_string(pool->used() + bytes),
                                   std::to_string(pool->capacity()));
        state->pool = pool;
        state->reserved = bytes;
    }
    mix.compensation = std::move(state);
}
} // namespace

bool same_compensation(const MixPlan& a, const MixPlan& b) noexcept {
    if (a.latency != b.latency || a.master_chain_latency != b.master_chain_latency || a.master_effects.line != b.master_effects.line || a.routes.size() != b.routes.size() || a.groups.size() != b.groups.size()) return false;
    for (std::size_t i = 0; i < a.routes.size(); ++i) {
        const auto& x = a.routes[i];
        const auto& y = b.routes[i];
        // A line also belongs to its send, so the signal of a removed one never plays into another group.
        if (x.output_delay != y.output_delay || x.output_line != y.output_line || x.parent != y.parent ||
            x.input_latency != y.input_latency || x.own_line != y.own_line || x.chain_latency != y.chain_latency || x.effects.line != y.effects.line ||
            !std::ranges::equal(x.sends, y.sends, [](const SendRoute& p, const SendRoute& q) {
                return p.delay == q.delay && p.line == q.line && (!p.delay || (p.id == q.id && p.group == q.group));
            })) return false;
    }
    for (std::size_t i = 0; i < a.groups.size(); ++i)
        if (a.groups[i].output_delay != b.groups[i].output_delay || a.groups[i].output_line != b.groups[i].output_line ||
            a.groups[i].chain_latency != b.groups[i].chain_latency || a.groups[i].effects.line != b.groups[i].effects.line)
            return false;
    return std::ranges::equal(a.keys, b.keys, [](const KeyFeed& x, const KeyFeed& y) {
        return x.source == y.source && x.pre == y.pre && x.delay == y.delay && x.wait == y.wait &&
               x.delay_line == y.delay_line && x.wait_line == y.wait_line;
    });
}

void DelayLine::process(std::span<float> l, std::span<float> r) noexcept {
    const auto size = static_cast<std::size_t>(delay);
    for (std::size_t i = 0; i < l.size(); ++i) {
        const auto ready = filled >= delay;
        const auto a = ready ? left[position] : 0.0f;
        const auto b = ready ? right[position] : 0.0f;
        left[position] = l[i];
        right[position] = r[i];
        l[i] = a;
        r[i] = b;
        if (++position == size) position = 0;
        if (!ready) ++filled;
    }
}

CompensationPool& live_compensation_pool() noexcept {
    static CompensationPool pool{playback_compensation_pool_bytes};
    return pool;
}

namespace {

std::shared_ptr<MixExecution> compile_mix_execution(const MixPlan& mix) {
    auto execution = std::make_shared<MixExecution>();
    const auto tracks = static_cast<std::uint32_t>(mix.routes.size());
    const auto groups = static_cast<std::uint32_t>(mix.groups.size());
    const auto master = tracks + groups;
    execution->track_count = tracks;
    execution->group_count = groups;
    execution->master_node = master;
    execution->nodes.resize(static_cast<std::size_t>(master) + 1);
    std::uint32_t port = 0;
    for (std::uint32_t i = 0; i < tracks; ++i) {
        auto& node = execution->nodes[i];
        node.kind = MixNodeKind::track;
        node.index = i;
        node.first_port = port;
        node.port_count = static_cast<std::uint16_t>(1 + mix.routes[i].sends.size());
        port += node.port_count;
    }
    for (std::uint32_t g = 0; g < groups; ++g) {
        auto& node = execution->nodes[tracks + g];
        node.kind = MixNodeKind::group;
        node.index = g;
        node.first_port = port;
        node.port_count = 1;
        ++port;
    }
    execution->nodes[master].kind = MixNodeKind::master;
    execution->nodes[master].index = 0;
    execution->nodes[master].first_port = port;
    execution->nodes[master].port_count = 0;
    execution->port_count = port;

    if (mix.order.empty()) {
        for (std::uint32_t i = 0; i < tracks; ++i) execution->serial_order.push_back(i);
        for (std::uint32_t g = 0; g < groups; ++g) {
            execution->serial_order.push_back(tracks + g);
            execution->group_order.push_back(g);
        }
    } else {
        std::vector<std::uint8_t> seen(execution->nodes.size(), 0);
        for (const auto raw : mix.order) {
            if (raw >= execution->nodes.size() || raw == master) continue;
            const auto node = static_cast<std::uint32_t>(raw);
            if (seen[node]) continue;
            seen[node] = 1;
            execution->serial_order.push_back(node);
            if (node >= tracks) execution->group_order.push_back(node - tracks);
        }
        for (std::uint32_t i = 0; i < master; ++i)
            if (!seen[i]) throw Error(ErrorCode::invalid, "Mix order does not cover every channel");
    }
    execution->serial_order.push_back(master);

    const auto add_edge = [&](std::uint32_t from, std::uint32_t to) {
        if (from == to || from >= execution->nodes.size() || to >= execution->nodes.size()) return;
        auto& successors = execution->nodes[from].successors;
        if (std::ranges::find(successors, to) == successors.end()) successors.push_back(to);
    };
    for (std::uint32_t i = 0; i < tracks; ++i) {
        const auto& route = mix.routes[i];
        if (route.parent != no_channel)
            add_edge(i, static_cast<std::uint32_t>(route.parent));
        else if (route.output != max_groups)
            add_edge(i, tracks + static_cast<std::uint32_t>(route.output));
        else
            add_edge(i, master);
        for (const auto& send : route.sends)
            add_edge(i, tracks + static_cast<std::uint32_t>(send.group));
    }
    for (std::uint32_t g = 0; g < groups; ++g) add_edge(tracks + g, master);
    const auto link_keys = [&](const std::vector<EffectStage>& chain, std::uint32_t consumer) {
        for (const auto& stage : chain) {
            if (stage.key >= mix.keys.size()) continue;
            const auto source = mix.keys[stage.key].source;
            if (source >= static_cast<std::size_t>(tracks + groups)) continue;
            const auto producer = source < tracks ? static_cast<std::uint32_t>(source)
                                                  : tracks + static_cast<std::uint32_t>(source - tracks);
            add_edge(producer, consumer);
        }
    };
    for (std::uint32_t i = 0; i < tracks; ++i) link_keys(mix.routes[i].chain, i);
    for (std::uint32_t g = 0; g < groups; ++g) link_keys(mix.groups[g].chain, tracks + g);
    link_keys(mix.master_chain, master);
    for (std::uint32_t from = 0; from < execution->nodes.size(); ++from) {
        auto& successors = execution->nodes[from].successors;
        std::ranges::sort(successors);
        for (const auto to : successors) execution->nodes[to].predecessors.push_back(from);
    }
    for (auto& node : execution->nodes) {
        std::ranges::sort(node.predecessors);
        node.predecessor_count = static_cast<std::uint32_t>(node.predecessors.size());
    }

    const auto add_input = [&](std::uint32_t target, std::uint32_t producer, std::uint16_t local) {
        const auto slot = execution->nodes[producer].first_port + local;
        execution->nodes[target].inputs.push_back({producer, local, slot});
    };
    for (const auto node_index : execution->serial_order) {
        if (node_index == master) break;
        const auto& node = execution->nodes[node_index];
        if (node.kind == MixNodeKind::track) {
            const auto& route = mix.routes[node.index];
            const auto add_main = [&] {
                if (route.parent != no_channel)
                    add_input(static_cast<std::uint32_t>(route.parent), node_index, 0);
                else if (route.output != max_groups)
                    add_input(tracks + static_cast<std::uint32_t>(route.output), node_index, 0);
                else
                    add_input(master, node_index, 0);
            };
            const auto add_sends = [&] {
                for (std::size_t k = 0; k < route.sends.size(); ++k)
                    add_input(tracks + static_cast<std::uint32_t>(route.sends[k].group), node_index,
                              static_cast<std::uint16_t>(1 + k));
            };
            if (route.delayed()) {
                add_sends();
                add_main();
            } else {
                add_main();
                add_sends();
            }
        } else if (node.kind == MixNodeKind::group) {
            add_input(master, node_index, 0);
        }
    }
    return execution;
}

void size_worker_scratch(MixWorkspace& workspace, MixNodeScratch& scratch) {
    scratch.events.resize(workspace.event_capacity);
    scratch.parameters.resize(workspace.parameter_capacity);
    scratch.deadline = {};
}

std::shared_ptr<MixWorkspace> make_mix_workspace(const MixPlan& mix, const PlaybackPlan& plan) {
    auto workspace = std::make_shared<MixWorkspace>();
    workspace->schedule_work = mix.schedule_work;
    const auto execution = mix.execution;
    workspace->first.assign(mix.routes.size(), 0);
    const auto active_capacity = mix.routes.size() * 3 + plan.processors.size() + plan.inputs.size() +
        plan.effect_channels.size() + mix.compensated_channels.size() + mix.folders.size() + 1;
    workspace->active.assign(std::max<std::size_t>(1, active_capacity), 0);
    const auto entries = std::min<std::size_t>(plan.voices.size(), MixScratch::block_occurrences);
    workspace->next.assign(entries, 0);
    workspace->voice.assign(entries, 0);
    workspace->buses.assign(mix.groups.size(), {});
    workspace->contributions.assign(execution ? execution->port_count : 0, {});
    workspace->port_active.assign(execution ? execution->port_count : 0, 0);
    workspace->node_active.assign(execution ? execution->nodes.size() : 0, 0);
    workspace->node_valid.assign(execution ? execution->nodes.size() : 0, 1);
    workspace->event_capacity = MixScratch::event_capacity;
    std::map<const ProcessorLane*, std::size_t> lane_points;
    std::size_t max_lanes = 0;
    for (const auto& lane : mix.points) {
        const auto count = ++lane_points[lane.lane];
        max_lanes = std::max(max_lanes, count);
    }
    workspace->parameter_capacity = std::max<std::size_t>(1, max_lanes) * (playback_block / parameter_point_frames + 1);
    workspace->workers.resize(1);
    size_worker_scratch(*workspace, workspace->workers.front());
    return workspace;
}

} // namespace

MixPlan prepare_mix(const Project& project, const PlaybackPlan& plan, bool force_production, CompensationPool* pool) {
    MixPlan mix{{}, linear_gain(project.master_gain)};
    const auto chain = [&](std::uint64_t owner, const std::vector<Insert>& slots, bool bypass) {
        std::vector<EffectStage> stages;
        for (const auto& slot : sounding(slots, bypass && !plan.runs_bypassed)) {
            if (!slot.state.type.empty()) {
                const auto lane = std::ranges::find_if(plan.effect_lanes, [&](const auto& item) {
                    return item->owner == owner && item->slot == slot.id;
                });
                if (lane == plan.effect_lanes.end()) continue;
                stages.push_back({{}, lane->get()});
                stages.back().slot = slot.id;
                const auto played = slot.notes.value ? slot.notes : TrackId{owner};
                if (const auto feed = std::ranges::find(plan.note_feeds, played, &NoteFeed::track);
                    lane->get()->note_input && feed != plan.note_feeds.end())
                    stages.back().notes = static_cast<std::size_t>(feed - plan.note_feeds.begin());
                if (!slot.key.channel) continue;
                stages.back().key = mix.keys.size();
                const auto track = std::ranges::find(plan.tracks, TrackId{slot.key.channel});
                const auto group = std::ranges::find(project.groups, GroupId{slot.key.channel}, &Group::id);
                auto& key = mix.keys.emplace_back();
                key.pre = slot.key.pre;
                // A track that plays nothing here has no channel, and its key is silent.
                if (track != plan.tracks.end()) key.source = static_cast<std::size_t>(track - plan.tracks.begin());
                else if (group != project.groups.end())
                    key.source = plan.tracks.size() + static_cast<std::size_t>(group - project.groups.begin());
                continue;
            }
            const auto found = std::ranges::find(plan.effects, slot.type, &EffectProvider::id);
            if (found == plan.effects.end()) continue;
            stages.push_back({(*found)->checked_kernel(slot.value), nullptr});
            stages.back().slot = slot.id;
        }
        return stages;
    };
    if (project.groups.size() > max_groups) throw Error(ErrorCode::limit, "Group budget exceeded");
    for (const auto& group : project.groups)
        mix.groups.push_back({group.id, linear_gain(group.gain), chain(group.id.value, group.inserts, group.effects_bypass)});
    for (std::size_t i = 0; i < mix.groups.size(); ++i) mix.groups[i].effects.bypass = project.groups[i].effects_bypass;
    mix.master_chain = chain(0, project.master_inserts, project.master_effects_bypass);
    mix.master_effects.bypass = project.master_effects_bypass;
    const auto destination = [&](GroupId id) -> std::size_t {
        if (!id.value) return max_groups;
        const auto found = std::ranges::find(mix.groups, id, &GroupMix::id);
        if (found == mix.groups.end()) throw Error(ErrorCode::invalid, "Missing group");
        return static_cast<std::size_t>(found - mix.groups.begin());
    };
    const auto production = !mix.groups.empty() || !project.master_inserts.empty() || force_production || !plan.stereo_channels.empty() || plan.historical_type.empty() || project.master_gain != 0 ||
        std::ranges::any_of(project.tracks, plays_into_parent) || std::ranges::any_of(project.tracks, [&plan](const Track& track) {
            const auto& type = track.instrument.type.empty() ? plan.default_type : track.instrument.type;
            return !track.regions.empty() || !track.inserts.empty() || track.mix != TrackMix{} || type != plan.historical_type ||
                   !track.automation.empty();
        }) || !project.master_automation.empty();
    mix.tracks.reserve(plan.tracks.size());
    const auto audibility = track_audibility(project);
    for (std::size_t position = 0; position < project.tracks.size(); ++position) {
        const auto& track = project.tracks[position];
        if (mix.tracks.size() == plan.tracks.size()) break;
        if (track.id != plan.tracks[mix.tracks.size()]) continue;
        const auto& audible = audibility[position];
        auto& route = mix.routes.emplace_back();
        // Tracks are in preorder, so the parent already has its channel.
        if (plays_into_parent(track))
            route.parent = static_cast<std::size_t>(std::ranges::find(plan.tracks, track.parent) - plan.tracks.begin());
        else route.output = destination(track.output);
        if (audible.carries) {
            route.folder = mix.folders.size();
            mix.folders.push_back({static_cast<std::uint16_t>(mix.tracks.size())});
        }
        route.passes = audible.passes;
        route.inverted = track.mix.inverted;
        for (const auto& send : track.sends)
            route.sends.push_back({send.id, destination(send.destination), {}, send.gain, send.pre, send.enabled});
        route.chain = chain(track.id.value, track.inserts, track.effects_bypass);
        route.effects.bypass = track.effects_bypass;
        route.silent = audible.muted || audible.soloed_out;
        route.static_gain = track.mix.gain;
        route.static_pan = track.mix.pan;
        if (!production) {
            // Express the historical live level in the same coefficient domain as production
            // so the first mix edit can interpolate from the actual previous output.
            mix.tracks.push_back({plan.historical_scale, plan.historical_scale});
            continue;
        }
        const auto gain = route.silent ? 0.0f : linear_gain(track.mix.gain);
        route.stereo = audible.carries || std::ranges::binary_search(plan.stereo_channels, mix.tracks.size()) || (!plan.regions.empty() && !track.regions.empty()) ||
            std::ranges::any_of(plan.processors, [&](const auto& lane) { return lane.channel == mix.tracks.size(); });
        route.muted = audible.muted;
        for (auto& send : route.sends) send.level = resolve_send(route, send, send.gain);
        if (const auto* lane = find_lane(track.automation, "gain")) route.gain_curve = resolve_curve(plan, *lane);
        if (const auto* lane = find_lane(track.automation, "pan")) route.pan_curve = resolve_curve(plan, *lane);
        if (!route.pan_curve.empty()) {
            mix.tracks.push_back({gain, gain});
            continue;
        }
        if (route.stereo) {
            const auto balance = static_cast<float>(track.mix.pan) / pan_limit;
            mix.tracks.push_back({gain * std::min(1.0f, 1 - balance), gain * std::min(1.0f, 1 + balance)});
            continue;
        }
        const auto angle = std::numbers::pi * (track.mix.pan + pan_limit) / (4 * pan_limit);
        mix.tracks.push_back({track.mix.pan == pan_limit ? 0.0f : gain * static_cast<float>(std::cos(angle)),
                              track.mix.pan == -pan_limit ? 0.0f : gain * static_cast<float>(std::sin(angle))});
    }
    for (std::size_t index = 0; index < project.groups.size() && index < mix.groups.size(); ++index)
        if (const auto* lane = find_lane(project.groups[index].automation, "gain"))
            mix.groups[index].gain_curve = resolve_curve(plan, *lane);
    if (const auto* lane = find_lane(project.master_automation, "gain")) mix.master_curve = resolve_curve(plan, *lane);
    for (const auto& key : mix.keys) {
        if (key.source < mix.routes.size()) mix.routes[key.source].tapped = true;
        else if (key.source - mix.routes.size() < mix.groups.size()) mix.groups[key.source - mix.routes.size()].tapped = true;
    }
    if (!mix.keys.empty() || !mix.folders.empty()) {
        for (const auto id : keyed_channel_order(project)) {
            if (const auto track = std::ranges::find(plan.tracks, TrackId{id}); track != plan.tracks.end())
                mix.order.push_back(static_cast<std::size_t>(track - plan.tracks.begin()));
            else if (const auto group = std::ranges::find(mix.groups, GroupId{id}, &GroupMix::id); group != mix.groups.end())
                mix.order.push_back(mix.routes.size() + static_cast<std::size_t>(group - mix.groups.begin()));
        }
    }
    compensate(mix, pool, plan.runs_bypassed);
    // Processor parameters follow the arrangement position their stage hears.
    const auto drive = [&](std::vector<ParameterAutomation>& into, ProcessorLane& device, std::string_view written,
                           const Automation& lane, const DeviceState& state) -> ParameterAutomation& {
        const auto parameter = device.parameter_of(state, written);
        ParameterAutomation driven{&device, std::string(parameter), resolve_curve(plan, lane)};
        const auto range = std::ranges::find(device.automation_ranges, parameter, &ProcessorLane::AutomationRange::parameter);
        if (range == device.automation_ranges.end()) {
            for (auto& value : driven.curve.values) value /= static_cast<float>(automation_normalized);
        } else {
            driven.scale = range->scale;
            driven.minimum = range->minimum;
            driven.maximum = range->maximum;
            // A project that was never opened in a session may still hold an older schema.
            const auto older = state.schema != device.schema && device.migrate_automation;
            for (std::size_t i = 0; i < lane.points.size(); ++i) {
                const auto value = older ? device.migrate_automation(state, written, lane.points[i].value) : lane.points[i].value;
                driven.curve.values[i] = static_cast<float>(scale_position(range->scale, range->minimum, range->maximum,
                                                                           static_cast<double>(value) / automation_units));
            }
        }
        return into.emplace_back(std::move(driven));
    };
    const auto parameters = [&](std::uint64_t owner, const std::vector<Automation>& lanes, const std::vector<Insert>& inserts,
                                const std::vector<EffectStage>& stages) {
        const auto first = mix.points.size();
        for (const auto& lane : lanes) {
            if (lane.slot.value == 0) continue;
            const auto stage = std::ranges::find_if(stages, [&](const EffectStage& item) {
                return item.lane && item.lane->owner == owner && item.lane->slot == lane.slot;
            });
            if (stage == stages.end()) continue; // Bypassed or unavailable.
            const auto insert = std::ranges::find(inserts, lane.slot, &Insert::id);
            if (insert == inserts.end()) continue;
            const auto& timed = stage->lane->timed_parameters;
            if (timed.empty()) drive(mix.parameters, *stage->lane, lane.parameter, lane, insert->state).upstream = stage->upstream;
            else if (const auto found = std::ranges::find(timed, stage->lane->parameter_of(insert->state, lane.parameter)); found != timed.end())
                drive(mix.points, *stage->lane, lane.parameter, lane, insert->state).index = static_cast<unsigned>(found - timed.begin());
        }
        std::ranges::sort(std::span(mix.points).subspan(first), {}, [](const ParameterAutomation& driven) {
            return std::pair(driven.lane->slot.value, driven.index);
        });
    };
    for (const auto& item : plan.processors) {
        // A running instrument plays ahead of the mix by its own latency.
        const auto track = std::ranges::find(project.tracks, plan.tracks[item.channel], &Track::id);
        if (track == project.tracks.end()) continue;
        const auto& timed = item.lane->timed_parameters;
        const auto first = mix.points.size();
        for (const auto& lane : track->automation) {
            const auto id = instrument_parameter(lane);
            if (id.empty()) continue;
            if (timed.empty()) drive(mix.parameters, *item.lane, id, lane, track->instrument).ahead = item.lane->latency;
            else if (const auto found = std::ranges::find(timed, item.lane->parameter_of(track->instrument, id)); found != timed.end())
                drive(mix.points, *item.lane, id, lane, track->instrument).index = static_cast<unsigned>(found - timed.begin());
        }
        std::ranges::sort(std::span(mix.points).subspan(first), {}, &ParameterAutomation::index);
    }
    for (std::size_t i = 0; i < mix.routes.size(); ++i) {
        const auto track = std::ranges::find(project.tracks, plan.tracks[i], &Track::id);
        if (track != project.tracks.end()) parameters(track->id.value, track->automation, track->inserts, mix.routes[i].chain);
    }
    for (std::size_t i = 0; i < project.groups.size() && i < mix.groups.size(); ++i)
        parameters(project.groups[i].id.value, project.groups[i].automation, project.groups[i].inserts, mix.groups[i].chain);
    parameters(0, project.master_automation, project.master_inserts, mix.master_chain);
    // Cheap off-callback work estimate: node base cost, insert lanes and the average number of
    // sounding notes over the plan. Four idle tracks and a handful of short hits score low; four
    // or more sustained or insert-heavy tracks score high. Generic data only, no device names.
    {
        std::uint64_t note_frames = 0;
        for (const auto& voice : plan.voices)
            if (voice.end > voice.begin) note_frames += voice.end - voice.begin;
        for (const auto& track : plan.processors)
            for (const auto& event : track.events)
                if (event.message.kind == ProcessorEventKind::note && event.message.on && event.until > event.frame)
                    note_frames += event.until - event.frame;
        std::uint64_t inserts = 0;
        for (const auto& route : mix.routes) inserts += route.chain.size();
        for (const auto& group : mix.groups) inserts += group.chain.size();
        inserts += mix.master_chain.size();
        const auto nodes = mix.routes.size() + mix.groups.size() + 1;
        const auto average_notes = note_frames / std::max<std::uint64_t>(1, plan.frames);
        mix.schedule_work = nodes + inserts * 3 + average_notes * 4;
    }
    mix.execution = compile_mix_execution(mix);
    mix.workspace = make_mix_workspace(mix, plan);
    return mix;
}

void prepare_mix_workers(const MixPlan& mix, unsigned workers) {
    if (!mix.workspace) return;
    auto& workspace = *mix.workspace;
    const auto count = std::max(1u, workers);
    if (workspace.workers.size() < count) {
        const auto old = workspace.workers.size();
        workspace.workers.resize(count);
        for (std::size_t i = old; i < count; ++i) size_worker_scratch(workspace, workspace.workers[i]);
    }
}

std::size_t mix_workspace_bytes(const MixPlan& mix) noexcept {
    if (!mix.workspace) return 0;
    const auto& workspace = *mix.workspace;
    auto bytes = sizeof(MixWorkspace);
    bytes += workspace.first.capacity() * sizeof(std::uint16_t);
    bytes += workspace.active.capacity() * sizeof(std::uint16_t);
    bytes += workspace.next.capacity() * sizeof(std::uint16_t);
    bytes += workspace.voice.capacity() * sizeof(std::uint32_t);
    bytes += workspace.buses.capacity() * sizeof(StereoBlock);
    bytes += workspace.contributions.capacity() * sizeof(StereoBlock);
    bytes += workspace.port_active.capacity();
    bytes += workspace.node_active.capacity();
    bytes += workspace.node_valid.capacity();
    for (const auto& worker : workspace.workers) {
        bytes += sizeof(MixNodeScratch);
        bytes += worker.events.capacity() * sizeof(ProcessorEvent);
        bytes += worker.parameters.capacity() * sizeof(ProcessorParameter);
    }
    return bytes;
}

namespace {
// The fader stage of a channel, whether or not a mute or a solo silences it.
StereoLevel open_level(const MixPlan& mix, std::size_t track, const LevelPreview& preview) noexcept {
    const bool gain = preview.target == LevelPreview::Target::track_gain && preview.index == track;
    const bool pan = preview.target == LevelPreview::Target::track_pan && preview.index == track;
    const auto& route = mix.routes[track];
    const auto level = linear_gain(gain ? preview.value : route.static_gain);
    if (!route.pan_curve.empty()) return {level, level};
    return channel_level(level, static_cast<float>(pan ? preview.value : route.static_pan), route.stereo);
}
} // namespace

StereoLevel track_level(const MixPlan& mix, std::size_t track, const LevelPreview& preview) noexcept {
    const bool previewed = preview.target == LevelPreview::Target::track_gain || preview.target == LevelPreview::Target::track_pan;
    if (!previewed || preview.index != track) return mix.tracks[track];
    return mix.routes[track].silent ? StereoLevel{} : open_level(mix, track, preview);
}

SendLevel send_level(const MixPlan& mix, std::size_t track, std::size_t send, const LevelPreview& preview) noexcept {
    const auto& route = mix.routes[track];
    return preview.target == LevelPreview::Target::send && preview.index == send_index(track, send)
        ? resolve_send(route, route.sends[send], preview.value) : route.sends[send].level;
}

float group_level(const MixPlan& mix, std::size_t group, const LevelPreview& preview) noexcept {
    return preview.target == LevelPreview::Target::group && preview.index == group
        ? linear_gain(preview.value) : mix.groups[group].gain;
}

float master_level(const MixPlan& mix, const LevelPreview& preview) noexcept {
    return preview.target == LevelPreview::Target::master ? linear_gain(preview.value) : mix.master;
}

float item_level(const PreparedRegion& item, const LevelPreview& preview) noexcept {
    return preview.target == LevelPreview::Target::item && !item.muted ? linear_gain(preview.value) * item.take_gain : item.gain;
}

void AudioTap::write(std::span<const float> l, std::span<const float> r) noexcept {
    const auto start = head.load(std::memory_order_relaxed);
    if (capacity - (start - tail.load(std::memory_order_acquire)) < l.size()) return;
    for (std::size_t i = 0; i < l.size(); ++i) {
        left[(start + i) % capacity] = l[i];
        right[(start + i) % capacity] = r[i];
    }
    head.store(start + l.size(), std::memory_order_release);
}

std::size_t AudioTap::read(std::span<float> l, std::span<float> r) noexcept {
    const auto start = tail.load(std::memory_order_relaxed);
    const auto count = std::min({head.load(std::memory_order_acquire) - start, l.size(), r.size()});
    for (std::size_t i = 0; i < count; ++i) {
        l[i] = left[(start + i) % capacity];
        r[i] = right[(start + i) % capacity];
    }
    tail.store(start + count, std::memory_order_release);
    return count;
}

namespace {

template<bool Profiled, class Work>
bool mix_stereo_reference_impl(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t first, std::span<float> left,
                     std::span<float> right, Work& work, std::span<StereoLevel> peaks, const MixRamp& ramp,
                     EffectTap* tap, MixProfile* profile) noexcept {
    const ScopedSubnormalGuard subnormal_guard;
    using Clock = std::chrono::steady_clock;
    const auto now = [] {
        if constexpr (Profiled) return Clock::now();
        else return 0;
    };
    const auto record = [&](std::size_t node, auto start, bool count_call = true) {
        if constexpr (Profiled) {
            if (node != no_graph_index && node < profile->nanos.size()) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
                if (elapsed > 0) profile->nanos[node] += static_cast<std::uint64_t>(elapsed);
                if (count_call) ++profile->calls[node];
            }
        } else {
            (void)node;
            (void)start;
            (void)count_call;
        }
    };

    const auto master_clear_t0 = now();
    std::ranges::fill(left, 0.0f);
    std::ranges::fill(right, 0.0f);
    if constexpr (Profiled) record(profile->master_node, master_clear_t0, false);

    // Sources end at plan.frames. Compensated paths drain for mix.latency more frames.
    const auto end = plan.frames + mix.latency;
    if (first >= end) return true;
    // Publish the single consumer's hazards before reading each latch. A
    // restart cannot divide automation and DSP across different instances.
    struct ProcessorBlock {
        const PlaybackPlan& source;
        explicit ProcessorBlock(const PlaybackPlan& schedule) noexcept : source(schedule) {
            for (const auto& track : source.processors) track.lane->begin_block();
            for (const auto& lane : source.effect_lanes) lane->begin_block();
        }
        ~ProcessorBlock() {
            for (const auto& track : source.processors) track.lane->end_block();
            for (const auto& lane : source.effect_lanes) lane->end_block();
        }
    } processor_block(plan);
    bool timing_valid = true;
    const auto load_start = [&](const LoadMeter* load) {
        return load && work.available_nanos ? Clock::now() : Clock::time_point{};
    };
    const auto load_end = [&](LoadMeter* load, Clock::time_point start) {
        if (load && work.available_nanos)
            load->add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count()));
    };
    if (work.available_nanos)
        for (const auto& load : mix.loads) load->begin(work.callback, work.available_nanos);
    const auto last = first + std::min<std::uint64_t>(left.size(), end - first);
    constexpr auto none = std::numeric_limits<std::uint16_t>::max();
    static_assert(MixScratch::block_occurrences < none && playback_max_tracks < none);
    static_assert(playback_max_occurrences <= std::numeric_limits<std::uint32_t>::max());
    std::fill_n(work.first.begin(), plan.tracks.size(), none);
    std::size_t channels = 0, entries = 0;
    visit_voices(plan, first, last, true, [&](std::size_t index) {
        const auto channel = plan.voices[index].channel;
        if (work.first[channel] == none) work.active[channels++] = channel;
        work.voice[entries] = static_cast<std::uint32_t>(index);
        work.next[entries] = work.first[channel];
        work.first[channel] = static_cast<std::uint16_t>(entries++);
    });
    for (std::size_t i = 0; i < mix.groups.size(); ++i) {
        const auto g_clear_t0 = now();
        std::fill_n(work.buses[i].left.begin(), left.size(), 0.0f);
        std::fill_n(work.buses[i].right.begin(), right.size(), 0.0f);
        if constexpr (Profiled) record(profile->group_node[i], g_clear_t0, false);
    }
    for (const auto& track : plan.processors) work.active[channels++] = track.channel;
    // Regions are grouped by channel in track order. Admit each region-only channel once.
    auto admitted = none;
    for (const auto& item : plan.regions) {
        if (item.begin >= last || item.end <= first || work.first[item.channel] != none || item.channel == admitted) continue;
        if (!std::ranges::any_of(plan.processors, [&](const auto& p) { return p.channel == item.channel; }))
            work.active[channels++] = item.channel;
        admitted = item.channel;
    }
    if (!work.live_left.empty() && channels < work.active.size()) work.active[channels++] = work.live_channel;
    for (const auto& input : plan.inputs)
        if (channels < work.active.size()) work.active[channels++] = input.channel;
    for (const auto channel : plan.effect_channels)
        if (channels < work.active.size()) work.active[channels++] = channel;
    for (const auto channel : mix.compensated_channels)
        if (channels < work.active.size()) work.active[channels++] = channel;
    for (auto& folder : mix.folders) {
        std::fill_n(folder.audio.left.begin(), left.size(), 0.0f);
        std::fill_n(folder.audio.right.begin(), right.size(), 0.0f);
        if (channels < work.active.size()) work.active[channels++] = folder.channel;
    }
    auto* lines = mix.compensation ? mix.compensation->lines.data() : nullptr;
    for (const auto& automation : mix.parameters) {
        // Block-rate parameter automation at the position the stage hears.
        const auto value = std::clamp(automation.curve.at(behind(first, automation.upstream) + automation.ahead), 0.0f, 1.0f);
        if (automation.lane->block_muted) continue;
        const auto version = automation.lane->version.load();
        if ((value != automation.delivered || version != automation.version) && automation.lane->instance &&
            automation.lane->instance->deliver(automation.parameter,
                std::clamp(scale_value(automation.scale, automation.minimum, automation.maximum, value),
                           automation.minimum, automation.maximum))) {
            automation.delivered = value;
            automation.version = version;
        }
    }
    const auto span = static_cast<float>(left.size());
    std::sort(work.active.begin(), work.active.begin() + channels);
    channels = static_cast<std::size_t>(std::unique(work.active.begin(), work.active.begin() + channels) - work.active.begin());
    const auto monitored = tap ? tap->slot.load(std::memory_order_relaxed) : 0;
    const auto watched = tap ? tap->channel.load(std::memory_order_relaxed) : 0;
    for (auto& key : mix.keys) {
        std::ranges::fill(key.audio.left, 0.0f);
        std::ranges::fill(key.audio.right, 0.0f);
    }
    const auto apply = [&](const EffectStage& stage, std::span<float> a, std::span<float> b) {
        const auto started = load_start(stage.load);
        if (stage.lane) {
            std::span<float> key_left, key_right;
            if (stage.key < mix.keys.size()) {
                auto& key = mix.keys[stage.key];
                key_left = std::span(key.audio.left).first(a.size());
                key_right = std::span(key.audio.right).first(b.size());
                if (key.delay_line != no_delay_line) lines[key.delay_line].process(key_left, key_right);
                if (key.wait_line != no_delay_line) lines[key.wait_line].process(a, b);
            }
            if (monitored && stage.lane->slot.value == monitored) tap->write(a, b);
            const auto* notes = stage.notes < plan.note_feeds.size() ? &plan.note_feeds[stage.notes] : nullptr;
            if (!process_effect(plan, *stage.lane, mix.points, first, stage.upstream, a, b, work.node, notes, key_left, key_right))
                timing_valid = false;
        }
        else stage.kernel.process(stage.kernel.coefficient, a, b);
        load_end(stage.load, started);
    };
    const auto smoothing = ramp.elapsed < ramp.duration;
    const auto position = [&ramp](std::size_t sample) {
        return static_cast<float>(std::min<std::size_t>(ramp.elapsed + sample, ramp.duration)) /
               static_cast<float>(ramp.duration);
    };
    for (const auto captured : {work.outputs, work.sources})
        for (auto& signal : captured) {
            std::ranges::fill(signal.left, 0.0f);
            std::ranges::fill(signal.right, 0.0f);
        }
    const auto capture = [](std::span<StereoBlock> into, std::size_t node, std::span<const float> a, std::span<const float> b) {
        if (node >= into.size()) return;
        std::ranges::copy(a, into[node].left.begin());
        std::ranges::copy(b, into[node].right.begin());
    };
    // Hands a channel's signal to the effects that listen to it. `level` is its fader at a sample.
    const auto feed_keys = [&](std::size_t node, std::span<const float> a, std::span<const float> b, const auto& level) {
        for (auto& key : mix.keys) {
            if (key.source != node) continue;
            for (std::size_t j = 0; j < a.size(); ++j) {
                const auto gain = key.pre ? StereoLevel{1, 1} : level(j);
                key.audio.left[j] = a[j] * gain.left;
                key.audio.right[j] = b[j] * gain.right;
            }
        }
    };
    // Runs a chain, or its dry input where the whole chain is bypassed (ADR-104). `node` counts as in MixRamp::effects_from.
    const auto run_chain = [&](const std::vector<EffectStage>& chain, const ChainSwitch& effects, std::size_t node,
                               std::span<float> a, std::span<float> b, const auto& stage) {
        const auto to = effects_level(effects);
        const auto from = smoothing && node < ramp.effects_from.size() ? ramp.effects_from[node] : to;
        const bool blended = to != 1.0f || from != 1.0f, waits = effects.line != no_delay_line;
        auto dry_left = std::span(work.dry_left).first(a.size()), dry_right = std::span(work.dry_right).first(b.size());
        if (!chain.empty() && (blended || waits)) {
            std::ranges::copy(a, dry_left.begin());
            std::ranges::copy(b, dry_right.begin());
            if (waits) lines[effects.line].process(dry_left, dry_right);
        }
        for (std::size_t i = 0; i < chain.size(); ++i) stage(i);
        if (chain.empty() || !blended) return;
        for (std::size_t j = 0; j < a.size(); ++j) {
            const auto level = smoothing ? std::lerp(from, to, position(j)) : to;
            a[j] = level == 0.0f ? dry_left[j] : std::lerp(dry_left[j], a[j], level);
            b[j] = level == 0.0f ? dry_right[j] : std::lerp(dry_right[j], b[j], level);
        }
    };
    const auto play_track = [&](std::uint16_t channel) {
        const auto track_t0 = now();
        const auto& route = mix.routes[channel];
        const auto gain = track_level(mix, channel, ramp.preview);
        const auto initial = smoothing ? ramp.from[channel] : gain;
        // Automated levels sweep linearly across the block, at the position this channel's output carries.
        const auto sweep = route.automated();
        const auto lane_from = sweep ? automation_level(route, behind(first, route.chain_latency)) : StereoLevel{1, 1};
        const auto lane_to = sweep ? automation_level(route, behind(first + left.size(), route.chain_latency)) : StereoLevel{1, 1};
        const auto lane_at = [&](std::size_t j) {
            const auto at = static_cast<float>(j) / span;
            return StereoLevel{std::lerp(lane_from.left, lane_to.left, at), std::lerp(lane_from.right, lane_to.right, at)};
        };
        // The automation stage in series with the fader.
        const auto fader_at = [&](std::size_t j) {
            const auto fraction = smoothing ? position(j) : 1.0f;
            StereoLevel value{std::lerp(initial.left, gain.left, fraction), std::lerp(initial.right, gain.right, fraction)};
            if (sweep) {
                const auto lane = lane_at(j);
                value.left *= lane.left;
                value.right *= lane.right;
            }
            return value;
        };
        struct SendRamp { SendLevel from, to; };
        std::array<SendRamp, max_sends> sends;
        bool pre_fader = false;
        for (std::size_t k = 0; k < route.sends.size(); ++k) {
            const auto to = send_level(mix, channel, k, ramp.preview);
            sends[k] = {smoothing && !ramp.sends_from.empty() ? ramp.sends_from[send_index(channel, k)] : to, to};
            pre_fader |= sends[k].from.pre != 0 || to.pre != 0;
        }
        const auto processor = std::ranges::lower_bound(plan.processors, channel, {}, &ProcessorTrack::channel);
        const bool plugin = processor != plan.processors.end() && processor->channel == channel;
        auto region = static_cast<std::size_t>(
            std::ranges::lower_bound(plan.regions, channel, {}, &PreparedRegion::channel) - plan.regions.begin());
        auto last_region = region;
        while (last_region < plan.regions.size() && plan.regions[last_region].channel == channel) ++last_region;
        const bool audio = last_region != region;
        // A stereo Sampler and other two-channel notes keep their image under the balance law.
        const bool wide = !plugin && std::ranges::binary_search(plan.stereo_channels, channel);
        const bool stereo = plugin || audio || wide;
        const bool delayed = route.delayed();
        const bool folder = route.folder != no_channel;
        if (!folder && !stereo && !delayed && !route.tapped && !pre_fader && work.sources.empty() && gain.left == 0 && gain.right == 0 && initial.left == 0 && initial.right == 0) {
            // The effects start afresh when the channel is heard again, and so does their dry side.
            if (route.effects.line != no_delay_line) lines[route.effects.line].reset();
            return;
        }
        auto mono = std::span(work.mono).first(left.size());
        std::ranges::fill(mono, 0.0f);
        auto other = stereo || folder ? std::span(work.right).first(left.size()) : mono;
        if (wide) std::ranges::fill(other, 0.0f);
        if (const auto input = std::ranges::lower_bound(plan.inputs, channel, {}, &LiveInput::channel);
            input != plan.inputs.end() && input->channel == channel)
            for (unsigned side = 0; side < 2; ++side) {
                const auto at = input->first + std::min(side, input->channels - 1);
                if (at >= work.inputs.size() || !work.inputs[at]) continue;
                std::copy_n(work.inputs[at] + work.input_offset, left.size(), (side ? other : mono).begin());
            }
        const auto instrument_start = load_start(route.load);
        for (auto index = work.first[channel]; index != none; index = work.next[index]) {
            const auto& voice = plan.voices[work.voice[index]];
            const auto start = std::max(first, voice.begin);
            const auto finish = std::min(last, voice.tail_end);
            const auto at = static_cast<std::size_t>(start - first), count = static_cast<std::size_t>(finish - start);
            if (wide) voice.note.add(start - voice.begin, mono.subspan(at, count), other.subspan(at, count));
            else voice.note.add(start - voice.begin, mono.subspan(at, count));
        }
        if (plugin) {
            std::ranges::fill(other, 0.0f);
            const auto count = static_cast<std::size_t>(last - first);
            if (!process_track(plan, *processor, mix.points, first, mono.first(count), other.first(count), work.node))
                timing_valid = false;
        }
        load_end(route.load, instrument_start);
        if (audio) {
            if (!plugin && !wide) std::ranges::copy(mono, other.begin());
            for (; region < last_region; ++region) {
                const auto& item = plan.regions[region];
                const bool moves = region == ramp.item.index;
                if (item.gain == 0.0f && !moves) continue;
                const auto& meta = item.content->metadata();
                const auto stop = item.offset + item.frames;
                const auto play_item = [&](auto&& sample_at) {
                    for (auto frame = std::max(first, item.begin); frame < std::min(last, item.end); ++frame) {
                        const auto position_numerator = (frame - item.origin) * meta.rate;
                        const auto at = position_numerator / plan.rate;
                        if (at >= item.frames) break;
                        // A reversed item reads its window from the end; fades follow the timeline position.
                        const auto source = item.reversed ? stop - 1 - at : item.offset + at;
                        const auto next = item.reversed ? (source > item.offset ? source - 1 : source) : std::min(source + 1, stop - 1);
                        const auto fraction = static_cast<float>(position_numerator % plan.rate) / static_cast<float>(plan.rate);
                        const auto sample = [&](unsigned side) {
                            return std::lerp(sample_at(source, side), sample_at(next, side), fraction);
                        };
                        // AUDIO-002 equal-power fades, so overlapping fades crossfade at constant power.
                        auto level = !moves ? item.gain : !smoothing ? ramp.item.target
                            : std::lerp(ramp.item.from, ramp.item.target, position(static_cast<std::size_t>(frame - first)));
                        const auto from_start = at, to_end = item.frames - at;
                        if (from_start < item.fade_in)
                            level *= std::sin(std::numbers::pi_v<float> * 0.5f * (static_cast<float>(from_start) + fraction) /
                                             static_cast<float>(item.fade_in));
                        if (to_end <= item.fade_out)
                            level *= std::sin(std::numbers::pi_v<float> * 0.5f * (static_cast<float>(to_end) - fraction) /
                                              static_cast<float>(item.fade_out));
                        mono[frame - first] += sample(0) * level;
                        other[frame - first] += sample(meta.channels - 1) * level;
                    }
                };
                if (work.realtime && item.stream) play_item(DiskSamples(*item.stream));
                else {
                    const auto samples = item.prepared ? std::span<const float>(*item.prepared) : item.content->samples();
                    play_item([&](std::uint64_t frame, unsigned side) { return samples[frame * meta.channels + side]; });
                }
            }
        }
        // Scheduled sources and live voices drive the same inserts, sidechains and sends.
        if (!work.live_left.empty() && channel == work.live_channel) {
            for (std::size_t i = 0; i < mono.size(); ++i) {
                mono[i] += work.live_left[i];
                if (stereo) other[i] += work.live_right[i];
            }
        }
        if (folder) {
            // The children arrive in stereo, so the channel balances the sum. Its own mono notes keep their centre level.
            if (!stereo) {
                const auto centre = channel_level(1.0f, 0, false).left;
                for (std::size_t j = 0; j < mono.size(); ++j) other[j] = mono[j] *= centre;
            }
            if (route.passes) {
                std::ranges::fill(mono, 0.0f);
                std::ranges::fill(other, 0.0f);
            }
            if (route.own_line != no_delay_line) lines[route.own_line].process(mono, other);
            const auto& children = mix.folders[route.folder].audio;
            for (std::size_t j = 0; j < mono.size(); ++j) {
                mono[j] += children.left[j];
                other[j] += children.right[j];
            }
        } else if (!stereo && (!route.chain.empty() || delayed)) {
            other = std::span(work.right).first(left.size());
            std::ranges::copy(mono, other.begin());
        }
        const auto polarity = polarity_level(route);
        const auto polarity_from = smoothing && !ramp.polarity_from.empty() ? ramp.polarity_from[channel] : polarity;
        if (polarity != 1.0f || polarity_from != 1.0f) {
            const bool split = other.data() != mono.data();
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto sign = smoothing ? std::lerp(polarity_from, polarity, position(j)) : polarity;
                mono[j] *= sign;
                if (split) other[j] *= sign;
            }
        }
        capture(work.sources, channel, mono, other);
        if constexpr (Profiled) record(profile->track_node[channel], track_t0, true);
        run_chain(route.chain, route.effects, channel, mono, other, [&](std::size_t stage_idx) {
            const auto stage_t0 = now();
            apply(route.chain[stage_idx], mono, other);
            if constexpr (Profiled) record(profile->track_insert_nodes[channel][stage_idx], stage_t0, true);
        });
        if (route.tapped) {
            // The solo of another track silences this one in the mix, not in what it drives.
            const bool soloed_out = route.silent && !route.muted;
            const auto level = soloed_out ? open_level(mix, channel, ramp.preview) : StereoLevel{};
            feed_keys(channel, mono, other, [&](std::size_t j) {
                if (!soloed_out) return fader_at(j);
                const auto lane = lane_at(j);
                return StereoLevel{level.left * lane.left, level.right * lane.right};
            });
        }
        if (watched && plan.tracks[channel].value == watched) {
            // The edges are free here: they are only filled below.
            auto shown_left = std::span(work.edge_left).first(mono.size()), shown_right = std::span(work.edge_right).first(mono.size());
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto fader = fader_at(j);
                shown_left[j] = mono[j] * fader.left;
                shown_right[j] = other[j] * fader.right;
            }
            tap->other.write(shown_left, shown_right);
        }
        if (channel < work.outputs.size())
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto fader = fader_at(j);
                work.outputs[channel].left[j] = mono[j] * fader.left;
                work.outputs[channel].right[j] = other[j] * fader.right;
            }
        const auto track_post_t0 = now();
        auto* bus = route.parent != no_channel ? &mix.folders[mix.routes[route.parent].folder].audio
            : route.output != max_groups ? &work.buses[route.output] : nullptr;
        auto* out_l = bus ? bus->left.data() : left.data();
        auto* out_r = bus ? bus->right.data() : right.data();
        StereoLevel peak;
        // The signal after the fader, then each edge on its own delay line before summing.
        auto el = std::span(work.edge_left).first(mono.size());
        auto er = std::span(work.edge_right).first(mono.size());
        for (std::size_t j = 0; j < mono.size(); ++j) {
            const auto fader = fader_at(j);
            el[j] = mono[j] * fader.left;
            er[j] = other[j] * fader.right;
            peak.left = std::max(peak.left, std::abs(el[j]));
            peak.right = std::max(peak.right, std::abs(er[j]));
        }
        const auto add = [](std::span<const float> a, std::span<const float> b, float* l, float* r) {
            for (std::size_t j = 0; j < a.size(); ++j) {
                l[j] += a[j];
                r[j] += b[j];
            }
        };
        if (!delayed) add(el, er, out_l, out_r);
        for (std::size_t k = 0; k < route.sends.size(); ++k) {
            const auto [from, to] = sends[k];
            const auto& send = route.sends[k];
            const bool silent = from.post == 0 && from.pre == 0 && to.post == 0 && to.pre == 0;
            if (silent && send.line == no_delay_line) continue;
            auto a = std::span(work.send_left).first(mono.size());
            auto b = std::span(work.send_right).first(mono.size());
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto at = smoothing ? position(j) : 1.0f;
                const auto post = smoothing ? std::lerp(from.post, to.post, at) : to.post;
                a[j] = el[j] * post;
                b[j] = er[j] * post;
                if (!pre_fader) continue;
                const auto pre = smoothing ? std::lerp(from.pre, to.pre, at) : to.pre;
                a[j] += mono[j] * pre;
                b[j] += other[j] * pre;
            }
            if (send.line != no_delay_line) lines[send.line].process(a, b);
            add(a, b, work.buses[send.group].left.data(), work.buses[send.group].right.data());
        }
        if (delayed) {
            if (route.output_line != no_delay_line) lines[route.output_line].process(el, er);
            add(el, er, out_l, out_r);
        }
        if (!peaks.empty()) {
            peaks[channel].left = std::max(peaks[channel].left, peak.left);
            peaks[channel].right = std::max(peaks[channel].right, peak.right);
        }
        if constexpr (Profiled) record(profile->track_node[channel], track_post_t0, false);
    };
    const auto play_group = [&](std::size_t index) {
        const auto& group = mix.groups[index];
        auto a = std::span(work.buses[index].left).first(left.size());
        auto b = std::span(work.buses[index].right).first(right.size());
        capture(work.sources, mix.routes.size() + index, a, b);
        run_chain(group.chain, group.effects, mix.routes.size() + index, a, b, [&](std::size_t stage_idx) {
            const auto stage_t0 = now();
            apply(group.chain[stage_idx], a, b);
            if constexpr (Profiled) record(profile->group_insert_nodes[index][stage_idx], stage_t0, true);
        });
        const auto group_t0 = now();
        StereoLevel peak;
        const auto lag = group.input_latency + group.chain_latency;
        const auto lane_from = group.gain_curve.empty() ? 1.0f : curve_gain(group.gain_curve.at(behind(first, lag)));
        const auto lane_to = group.gain_curve.empty() ? 1.0f : curve_gain(group.gain_curve.at(behind(first + left.size(), lag)));
        const auto to = group_level(mix, index, ramp.preview);
        const auto from = smoothing && !ramp.groups_from.empty() ? ramp.groups_from[index] : to;
        const auto level_at = [&](std::size_t j) {
            return (smoothing ? std::lerp(from, to, position(j)) : to) * std::lerp(lane_from, lane_to, static_cast<float>(j) / span);
        };
        if (group.tapped)
            feed_keys(mix.routes.size() + index, a, b, [&](std::size_t j) {
                const auto level = level_at(j);
                return StereoLevel{level, level};
            });
        for (std::size_t j = 0; j < left.size(); ++j) {
            const auto level = level_at(j);
            a[j] *= level;
            b[j] *= level;
            peak.left = std::max(peak.left, std::abs(a[j]));
            peak.right = std::max(peak.right, std::abs(b[j]));
        }
        capture(work.outputs, mix.routes.size() + index, a, b);
        if (watched && group.id.value == watched) tap->other.write(a, b);
        if (group.output_line != no_delay_line) lines[group.output_line].process(a, b);
        for (std::size_t j = 0; j < left.size(); ++j) {
            left[j] += a[j];
            right[j] += b[j];
        }
        if (peaks.size() > plan.tracks.size() + index) {
            auto& level = peaks[plan.tracks.size() + index];
            level.left = std::max(level.left, peak.left);
            level.right = std::max(level.right, peak.right);
        }
        if constexpr (Profiled) record(profile->group_node[index], group_t0, true);
    };
    if (mix.order.empty()) {
        for (std::size_t i = 0; i < channels; ++i) play_track(work.active[i]);
        for (std::size_t index = 0; index < mix.groups.size(); ++index) play_group(index);
    } else {
        const auto active = std::span(work.active).first(channels);
        for (const auto node : mix.order) {
            if (node >= mix.routes.size()) play_group(node - mix.routes.size());
            else if (std::ranges::binary_search(active, static_cast<std::uint16_t>(node))) play_track(static_cast<std::uint16_t>(node));
        }
    }
    capture(work.sources, mix.routes.size() + mix.groups.size(), left, right);
    run_chain(mix.master_chain, mix.master_effects, mix.routes.size() + mix.groups.size(), left, right, [&](std::size_t stage_idx) {
        const auto stage_t0 = now();
        apply(mix.master_chain[stage_idx], left, right);
        if constexpr (Profiled) record(profile->master_insert_nodes[stage_idx], stage_t0, true);
    });
    const auto master_t0 = now();
    const auto master = master_level(mix, ramp.preview);
    const auto master_from = mix.master_curve.empty() ? 1.0f : curve_gain(mix.master_curve.at(behind(first, mix.latency)));
    const auto master_to = mix.master_curve.empty() ? 1.0f : curve_gain(mix.master_curve.at(behind(first + left.size(), mix.latency)));
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto gain = (smoothing ? std::lerp(ramp.master_from, master, position(i)) : master) *
                          std::lerp(master_from, master_to, static_cast<float>(i) / span);
        left[i] *= gain;
        right[i] *= gain;
    }
    capture(work.outputs, mix.routes.size() + mix.groups.size(), left, right);
    if (!timing_valid) {
        // ADR-031: a processor whose latency changed misaligns every compensated edge. Suppress the block.
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
    }
    if constexpr (Profiled) record(profile->master_node, master_t0, true);
    return timing_valid;
}

// Compiled execution path: one method per node, driven by the immutable MixExecution plan.
template<bool Parallel>
struct CompiledMix {
    using Clock = std::chrono::steady_clock;
    static constexpr auto none = std::numeric_limits<std::uint16_t>::max();

    const PlaybackPlan& plan;
    const MixPlan& mix;
    MixScratch& context;
    MixWorkspace& workspace;
    MixNodeScratch& node;
    std::uint64_t first, last;
    std::span<float> left, right;
    std::span<StereoLevel> peaks;
    const MixRamp& ramp;
    EffectTap* tap;
    std::uint32_t node_index{};
    bool timing_valid{true};
    bool smoothing{};
    float span{};
    DelayLine* lines{};

    CompiledMix(const PlaybackPlan& schedule, const MixPlan& prepared, MixScratch& call,
                MixWorkspace& space, MixNodeScratch& scratch, std::uint64_t first_frame,
                std::uint64_t last_frame, std::span<float> output_left, std::span<float> output_right,
                std::span<StereoLevel> channel_peaks, const MixRamp& smoothing_ramp, EffectTap* effect_tap,
                std::uint32_t current_node = 0) noexcept
        : plan(schedule), mix(prepared), context(call), workspace(space), node(scratch),
          first(first_frame), last(last_frame), left(output_left), right(output_right), peaks(channel_peaks),
          ramp(smoothing_ramp), tap(effect_tap), node_index(current_node),
          smoothing(smoothing_ramp.elapsed < smoothing_ramp.duration), span(static_cast<float>(output_left.size())),
          lines(prepared.compensation ? prepared.compensation->lines.data() : nullptr) {
        scratch.deadline = call.deadline;
    }

    Clock::time_point load_start(const LoadMeter* load) const {
        return load && context.available_nanos ? Clock::now() : Clock::time_point{};
    }
    void load_end(LoadMeter* load, Clock::time_point started) {
        if (load && context.available_nanos)
            load->add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count()));
    }
    float position(std::size_t sample) const {
        return static_cast<float>(std::min<std::size_t>(ramp.elapsed + sample, ramp.duration)) /
               static_cast<float>(ramp.duration);
    }

    void apply(const EffectStage& stage, std::span<float> a, std::span<float> b) {
        const auto started = load_start(stage.load);
        if (stage.lane) {
            std::span<float> key_left, key_right;
            if (stage.key < mix.keys.size()) {
                auto& key = mix.keys[stage.key];
                key_left = std::span(key.audio.left).first(a.size());
                key_right = std::span(key.audio.right).first(b.size());
                if (key.delay_line != no_delay_line) lines[key.delay_line].process(key_left, key_right);
                if (key.wait_line != no_delay_line) lines[key.wait_line].process(a, b);
            }
            if (workspace.monitored && stage.lane->slot.value == workspace.monitored) tap->write(a, b);
            const auto* notes = stage.notes < plan.note_feeds.size() ? &plan.note_feeds[stage.notes] : nullptr;
            if (!process_effect(plan, *stage.lane, mix.points, first, stage.upstream, a, b, node, notes, key_left, key_right))
                timing_valid = false;
        } else {
            stage.kernel.process(stage.kernel.coefficient, a, b);
        }
        load_end(stage.load, started);
    }

    static void capture(std::span<StereoBlock> into, std::size_t index, std::span<const float> a, std::span<const float> b) {
        if (index >= into.size()) return;
        std::ranges::copy(a, into[index].left.begin());
        std::ranges::copy(b, into[index].right.begin());
    }

    template<class Level>
    void feed_keys(std::size_t owner, std::span<const float> a, std::span<const float> b, const Level& level) {
        for (auto& key : mix.keys) {
            if (key.source != owner) continue;
            for (std::size_t j = 0; j < a.size(); ++j) {
                const auto gain = key.pre ? StereoLevel{1, 1} : level(j);
                key.audio.left[j] = a[j] * gain.left;
                key.audio.right[j] = b[j] * gain.right;
            }
        }
    }

    void run_chain(const std::vector<EffectStage>& chain, const ChainSwitch& effects, std::size_t owner,
                   std::span<float> a, std::span<float> b) {
        const auto to = effects_level(effects);
        const auto from = smoothing && owner < ramp.effects_from.size() ? ramp.effects_from[owner] : to;
        const bool blended = to != 1.0f || from != 1.0f, waits = effects.line != no_delay_line;
        auto dry_left = std::span(node.dry_left).first(a.size());
        auto dry_right = std::span(node.dry_right).first(b.size());
        if (!chain.empty() && (blended || waits)) {
            std::ranges::copy(a, dry_left.begin());
            std::ranges::copy(b, dry_right.begin());
            if (waits) lines[effects.line].process(dry_left, dry_right);
        }
        for (const auto& stage : chain) apply(stage, a, b);
        if (chain.empty() || !blended) return;
        for (std::size_t j = 0; j < a.size(); ++j) {
            const auto level = smoothing ? std::lerp(from, to, position(j)) : to;
            a[j] = level == 0.0f ? dry_left[j] : std::lerp(dry_left[j], a[j], level);
            b[j] = level == 0.0f ? dry_right[j] : std::lerp(dry_right[j], b[j], level);
        }
    }

    void prepare() {
        static_assert(MixScratch::block_occurrences < none && playback_max_tracks < none);
        static_assert(playback_max_occurrences <= std::numeric_limits<std::uint32_t>::max());
        std::fill_n(workspace.first.begin(), plan.tracks.size(), none);
        std::size_t channels = 0, entries = 0;
        visit_voices(plan, first, last, true, [&](std::size_t index) {
            const auto channel = plan.voices[index].channel;
            if (workspace.first[channel] == none) workspace.active[channels++] = channel;
            workspace.voice[entries] = static_cast<std::uint32_t>(index);
            workspace.next[entries] = workspace.first[channel];
            workspace.first[channel] = static_cast<std::uint16_t>(entries++);
        });
        for (std::size_t i = 0; i < mix.groups.size(); ++i) {
            std::fill_n(workspace.buses[i].left.begin(), left.size(), 0.0f);
            std::fill_n(workspace.buses[i].right.begin(), right.size(), 0.0f);
        }
        for (const auto& track : plan.processors) workspace.active[channels++] = track.channel;
        auto admitted = none;
        for (const auto& item : plan.regions) {
            if (item.begin >= last || item.end <= first || workspace.first[item.channel] != none || item.channel == admitted) continue;
            if (!std::ranges::any_of(plan.processors, [&](const auto& p) { return p.channel == item.channel; }))
                workspace.active[channels++] = item.channel;
            admitted = item.channel;
        }
        if (!context.live_left.empty() && channels < workspace.active.size()) workspace.active[channels++] = context.live_channel;
        for (const auto& input : plan.inputs)
            if (channels < workspace.active.size()) workspace.active[channels++] = input.channel;
        for (const auto channel : plan.effect_channels)
            if (channels < workspace.active.size()) workspace.active[channels++] = channel;
        for (const auto channel : mix.compensated_channels)
            if (channels < workspace.active.size()) workspace.active[channels++] = channel;
        for (auto& folder : mix.folders) {
            std::fill_n(folder.audio.left.begin(), left.size(), 0.0f);
            std::fill_n(folder.audio.right.begin(), right.size(), 0.0f);
            if (channels < workspace.active.size()) workspace.active[channels++] = folder.channel;
        }
        for (const auto& automation : mix.parameters) {
            const auto value = std::clamp(automation.curve.at(behind(first, automation.upstream) + automation.ahead), 0.0f, 1.0f);
            if (automation.lane->block_muted) continue;
            const auto version = automation.lane->version.load();
            if ((value != automation.delivered || version != automation.version) && automation.lane->instance &&
                automation.lane->instance->deliver(automation.parameter,
                    std::clamp(scale_value(automation.scale, automation.minimum, automation.maximum, value),
                               automation.minimum, automation.maximum))) {
                automation.delivered = value;
                automation.version = version;
            }
        }
        std::sort(workspace.active.begin(), workspace.active.begin() + channels);
        channels = static_cast<std::size_t>(std::unique(workspace.active.begin(), workspace.active.begin() + channels) - workspace.active.begin());
        workspace.active_count = channels;
        workspace.monitored = tap ? tap->slot.load(std::memory_order_relaxed) : 0;
        workspace.watched = tap ? tap->channel.load(std::memory_order_relaxed) : 0;
        for (auto& key : mix.keys) {
            std::ranges::fill(key.audio.left, 0.0f);
            std::ranges::fill(key.audio.right, 0.0f);
        }
        for (const auto captured : {context.outputs, context.sources})
            for (auto& signal : captured) {
                std::ranges::fill(signal.left, 0.0f);
                std::ranges::fill(signal.right, 0.0f);
            }
        if constexpr (Parallel) {
            std::ranges::fill(workspace.port_active, 0);
            std::ranges::fill(workspace.node_valid, 1);
            std::ranges::fill(workspace.node_active, 0);
            const auto& execution = *mix.execution;
            for (std::size_t i = 0; i < channels; ++i) {
                const auto channel = workspace.active[i];
                if (channel < execution.nodes.size()) workspace.node_active[channel] = 1;
            }
            for (std::uint32_t g = 0; g < execution.group_count; ++g)
                workspace.node_active[execution.track_count + g] = 1;
            workspace.node_active[execution.master_node] = 1;
        }
    }

    void sum_inputs(std::uint32_t target, std::span<float> out_left, std::span<float> out_right) {
        const auto& execution = *mix.execution;
        std::ranges::fill(out_left, 0.0f);
        std::ranges::fill(out_right, 0.0f);
        for (const auto& input : execution.nodes[target].inputs) {
            if (input.slot >= workspace.port_active.size() || !workspace.port_active[input.slot]) continue;
            const auto& contribution = workspace.contributions[input.slot];
            for (std::size_t j = 0; j < out_left.size(); ++j) {
                out_left[j] += contribution.left[j];
                out_right[j] += contribution.right[j];
            }
        }
    }

    void store_port(std::uint16_t local, std::span<const float> a, std::span<const float> b) {
        const auto slot = mix.execution->nodes[node_index].first_port + local;
        auto& destination = workspace.contributions[slot];
        std::ranges::copy(a, destination.left.begin());
        std::ranges::copy(b, destination.right.begin());
        workspace.port_active[slot] = 1;
    }

    void track(std::uint16_t channel) {
        const auto& route = mix.routes[channel];
        const auto gain = track_level(mix, channel, ramp.preview);
        const auto initial = smoothing ? ramp.from[channel] : gain;
        const auto sweep = route.automated();
        const auto lane_from = sweep ? automation_level(route, behind(first, route.chain_latency)) : StereoLevel{1, 1};
        const auto lane_to = sweep ? automation_level(route, behind(first + left.size(), route.chain_latency)) : StereoLevel{1, 1};
        const auto lane_at = [&](std::size_t j) {
            const auto at = static_cast<float>(j) / span;
            return StereoLevel{std::lerp(lane_from.left, lane_to.left, at), std::lerp(lane_from.right, lane_to.right, at)};
        };
        const auto fader_at = [&](std::size_t j) {
            const auto fraction = smoothing ? position(j) : 1.0f;
            StereoLevel value{std::lerp(initial.left, gain.left, fraction), std::lerp(initial.right, gain.right, fraction)};
            if (sweep) {
                const auto lane = lane_at(j);
                value.left *= lane.left;
                value.right *= lane.right;
            }
            return value;
        };
        struct SendRamp { SendLevel from, to; };
        std::array<SendRamp, max_sends> sends;
        bool pre_fader = false;
        for (std::size_t k = 0; k < route.sends.size(); ++k) {
            const auto to = send_level(mix, channel, k, ramp.preview);
            sends[k] = {smoothing && !ramp.sends_from.empty() ? ramp.sends_from[send_index(channel, k)] : to, to};
            pre_fader |= sends[k].from.pre != 0 || to.pre != 0;
        }
        const auto processor = std::ranges::lower_bound(plan.processors, channel, {}, &ProcessorTrack::channel);
        const bool plugin = processor != plan.processors.end() && processor->channel == channel;
        auto region = static_cast<std::size_t>(
            std::ranges::lower_bound(plan.regions, channel, {}, &PreparedRegion::channel) - plan.regions.begin());
        auto last_region = region;
        while (last_region < plan.regions.size() && plan.regions[last_region].channel == channel) ++last_region;
        const bool audio = last_region != region;
        const bool wide = !plugin && std::ranges::binary_search(plan.stereo_channels, channel);
        const bool stereo = plugin || audio || wide;
        const bool delayed = route.delayed();
        const bool folder = route.folder != no_channel;
        if (!folder && !stereo && !delayed && !route.tapped && !pre_fader && context.sources.empty() && gain.left == 0 && gain.right == 0 && initial.left == 0 && initial.right == 0) {
            if (route.effects.line != no_delay_line) lines[route.effects.line].reset();
            return;
        }
        auto mono = std::span(node.mono).first(left.size());
        std::ranges::fill(mono, 0.0f);
        auto other = stereo || folder ? std::span(node.right).first(left.size()) : mono;
        if (wide) std::ranges::fill(other, 0.0f);
        if (const auto input = std::ranges::lower_bound(plan.inputs, channel, {}, &LiveInput::channel);
            input != plan.inputs.end() && input->channel == channel)
            for (unsigned side = 0; side < 2; ++side) {
                const auto at = input->first + std::min(side, input->channels - 1);
                if (at >= context.inputs.size() || !context.inputs[at]) continue;
                std::copy_n(context.inputs[at] + context.input_offset, left.size(), (side ? other : mono).begin());
            }
        const auto instrument_start = load_start(route.load);
        for (auto index = workspace.first[channel]; index != none; index = workspace.next[index]) {
            const auto& voice = plan.voices[workspace.voice[index]];
            const auto start = std::max(first, voice.begin);
            const auto finish = std::min(last, voice.tail_end);
            const auto at = static_cast<std::size_t>(start - first), count = static_cast<std::size_t>(finish - start);
            if (wide) voice.note.add(start - voice.begin, mono.subspan(at, count), other.subspan(at, count));
            else voice.note.add(start - voice.begin, mono.subspan(at, count));
        }
        if (plugin) {
            std::ranges::fill(other, 0.0f);
            const auto count = static_cast<std::size_t>(last - first);
            if (!process_track(plan, *processor, mix.points, first, mono.first(count), other.first(count), node))
                timing_valid = false;
        }
        load_end(route.load, instrument_start);
        if (audio) {
            if (!plugin && !wide) std::ranges::copy(mono, other.begin());
            for (; region < last_region; ++region) {
                const auto& item = plan.regions[region];
                const bool moves = region == ramp.item.index;
                if (item.gain == 0.0f && !moves) continue;
                const auto& meta = item.content->metadata();
                const auto stop = item.offset + item.frames;
                const auto play_item = [&](auto&& sample_at) {
                    for (auto frame = std::max(first, item.begin); frame < std::min(last, item.end); ++frame) {
                        const auto position_numerator = (frame - item.origin) * meta.rate;
                        const auto at = position_numerator / plan.rate;
                        if (at >= item.frames) break;
                        const auto source = item.reversed ? stop - 1 - at : item.offset + at;
                        const auto next = item.reversed ? (source > item.offset ? source - 1 : source) : std::min(source + 1, stop - 1);
                        const auto fraction = static_cast<float>(position_numerator % plan.rate) / static_cast<float>(plan.rate);
                        const auto sample = [&](unsigned side) {
                            return std::lerp(sample_at(source, side), sample_at(next, side), fraction);
                        };
                        auto level = !moves ? item.gain : !smoothing ? ramp.item.target
                            : std::lerp(ramp.item.from, ramp.item.target, position(static_cast<std::size_t>(frame - first)));
                        const auto from_start = at, to_end = item.frames - at;
                        if (from_start < item.fade_in)
                            level *= std::sin(std::numbers::pi_v<float> * 0.5f * (static_cast<float>(from_start) + fraction) /
                                             static_cast<float>(item.fade_in));
                        if (to_end <= item.fade_out)
                            level *= std::sin(std::numbers::pi_v<float> * 0.5f * (static_cast<float>(to_end) - fraction) /
                                              static_cast<float>(item.fade_out));
                        mono[frame - first] += sample(0) * level;
                        other[frame - first] += sample(meta.channels - 1) * level;
                    }
                };
                if (context.realtime && item.stream) play_item(DiskSamples(*item.stream));
                else {
                    const auto samples = item.prepared ? std::span<const float>(*item.prepared) : item.content->samples();
                    play_item([&](std::uint64_t frame, unsigned side) { return samples[frame * meta.channels + side]; });
                }
            }
        }
        if (!context.live_left.empty() && channel == context.live_channel) {
            for (std::size_t i = 0; i < mono.size(); ++i) {
                mono[i] += context.live_left[i];
                if (stereo) other[i] += context.live_right[i];
            }
        }
        if (folder) {
            if (!stereo) {
                const auto centre = channel_level(1.0f, 0, false).left;
                for (std::size_t j = 0; j < mono.size(); ++j) other[j] = mono[j] *= centre;
            }
            if (route.passes) {
                std::ranges::fill(mono, 0.0f);
                std::ranges::fill(other, 0.0f);
            }
            if (route.own_line != no_delay_line) lines[route.own_line].process(mono, other);
            if constexpr (Parallel) {
                auto& children = mix.folders[route.folder].audio;
                sum_inputs(node_index, std::span(children.left).first(mono.size()),
                           std::span(children.right).first(other.size()));
            }
            const auto& children = mix.folders[route.folder].audio;
            for (std::size_t j = 0; j < mono.size(); ++j) {
                mono[j] += children.left[j];
                other[j] += children.right[j];
            }
        } else if (!stereo && (!route.chain.empty() || delayed)) {
            other = std::span(node.right).first(left.size());
            std::ranges::copy(mono, other.begin());
        }
        const auto polarity = polarity_level(route);
        const auto polarity_from = smoothing && !ramp.polarity_from.empty() ? ramp.polarity_from[channel] : polarity;
        if (polarity != 1.0f || polarity_from != 1.0f) {
            const bool split = other.data() != mono.data();
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto sign = smoothing ? std::lerp(polarity_from, polarity, position(j)) : polarity;
                mono[j] *= sign;
                if (split) other[j] *= sign;
            }
        }
        capture(context.sources, channel, mono, other);
        run_chain(route.chain, route.effects, channel, mono, other);
        if (route.tapped) {
            const bool soloed_out = route.silent && !route.muted;
            const auto level = soloed_out ? open_level(mix, channel, ramp.preview) : StereoLevel{};
            feed_keys(channel, mono, other, [&](std::size_t j) {
                if (!soloed_out) return fader_at(j);
                const auto lane = lane_at(j);
                return StereoLevel{level.left * lane.left, level.right * lane.right};
            });
        }
        if (workspace.watched && plan.tracks[channel].value == workspace.watched) {
            auto shown_left = std::span(node.edge_left).first(mono.size()), shown_right = std::span(node.edge_right).first(mono.size());
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto fader = fader_at(j);
                shown_left[j] = mono[j] * fader.left;
                shown_right[j] = other[j] * fader.right;
            }
            tap->other.write(shown_left, shown_right);
        }
        if (channel < context.outputs.size())
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto fader = fader_at(j);
                context.outputs[channel].left[j] = mono[j] * fader.left;
                context.outputs[channel].right[j] = other[j] * fader.right;
            }
        StereoLevel peak;
        auto el = std::span(node.edge_left).first(mono.size());
        auto er = std::span(node.edge_right).first(mono.size());
        for (std::size_t j = 0; j < mono.size(); ++j) {
            const auto fader = fader_at(j);
            el[j] = mono[j] * fader.left;
            er[j] = other[j] * fader.right;
            peak.left = std::max(peak.left, std::abs(el[j]));
            peak.right = std::max(peak.right, std::abs(er[j]));
        }
        const auto add = [](std::span<const float> a, std::span<const float> b, float* l, float* r) {
            for (std::size_t j = 0; j < a.size(); ++j) {
                l[j] += a[j];
                r[j] += b[j];
            }
        };
        const auto send_block = [&](std::size_t k, auto&& use) {
            const auto [from, to] = sends[k];
            const auto& send = route.sends[k];
            const bool silent = from.post == 0 && from.pre == 0 && to.post == 0 && to.pre == 0;
            if (silent && send.line == no_delay_line) return;
            auto a = std::span(node.send_left).first(mono.size());
            auto b = std::span(node.send_right).first(mono.size());
            for (std::size_t j = 0; j < mono.size(); ++j) {
                const auto at = smoothing ? position(j) : 1.0f;
                const auto post = smoothing ? std::lerp(from.post, to.post, at) : to.post;
                a[j] = el[j] * post;
                b[j] = er[j] * post;
                if (!pre_fader) continue;
                const auto pre = smoothing ? std::lerp(from.pre, to.pre, at) : to.pre;
                a[j] += mono[j] * pre;
                b[j] += other[j] * pre;
            }
            if (send.line != no_delay_line) lines[send.line].process(a, b);
            use(a, b, send);
        };
        if constexpr (Parallel) {
            if (!delayed) store_port(0, el, er);
            for (std::size_t k = 0; k < route.sends.size(); ++k)
                send_block(k, [&](std::span<const float> a, std::span<const float> b, const SendRoute&) {
                    store_port(static_cast<std::uint16_t>(1 + k), a, b);
                });
            if (delayed) {
                if (route.output_line != no_delay_line) lines[route.output_line].process(el, er);
                store_port(0, el, er);
            }
        } else {
            auto* bus = route.parent != no_channel ? &mix.folders[mix.routes[route.parent].folder].audio
                : route.output != max_groups ? &workspace.buses[route.output] : nullptr;
            auto* out_l = bus ? bus->left.data() : left.data();
            auto* out_r = bus ? bus->right.data() : right.data();
            if (!delayed) add(el, er, out_l, out_r);
            for (std::size_t k = 0; k < route.sends.size(); ++k)
                send_block(k, [&](std::span<const float> a, std::span<const float> b, const SendRoute& send) {
                    add(a, b, workspace.buses[send.group].left.data(), workspace.buses[send.group].right.data());
                });
            if (delayed) {
                if (route.output_line != no_delay_line) lines[route.output_line].process(el, er);
                add(el, er, out_l, out_r);
            }
        }
        if (!peaks.empty()) {
            peaks[channel].left = std::max(peaks[channel].left, peak.left);
            peaks[channel].right = std::max(peaks[channel].right, peak.right);
        }
    }

    void group(std::size_t index) {
        const auto& group = mix.groups[index];
        if constexpr (Parallel) {
            sum_inputs(node_index, std::span(workspace.buses[index].left).first(left.size()),
                       std::span(workspace.buses[index].right).first(right.size()));
        }
        auto a = std::span(workspace.buses[index].left).first(left.size());
        auto b = std::span(workspace.buses[index].right).first(right.size());
        capture(context.sources, mix.routes.size() + index, a, b);
        run_chain(group.chain, group.effects, mix.routes.size() + index, a, b);
        StereoLevel peak;
        const auto lag = group.input_latency + group.chain_latency;
        const auto lane_from = group.gain_curve.empty() ? 1.0f : curve_gain(group.gain_curve.at(behind(first, lag)));
        const auto lane_to = group.gain_curve.empty() ? 1.0f : curve_gain(group.gain_curve.at(behind(first + left.size(), lag)));
        const auto to = group_level(mix, index, ramp.preview);
        const auto from = smoothing && !ramp.groups_from.empty() ? ramp.groups_from[index] : to;
        const auto level_at = [&](std::size_t j) {
            return (smoothing ? std::lerp(from, to, position(j)) : to) * std::lerp(lane_from, lane_to, static_cast<float>(j) / span);
        };
        if (group.tapped)
            feed_keys(mix.routes.size() + index, a, b, [&](std::size_t j) {
                const auto level = level_at(j);
                return StereoLevel{level, level};
            });
        for (std::size_t j = 0; j < left.size(); ++j) {
            const auto level = level_at(j);
            a[j] *= level;
            b[j] *= level;
            peak.left = std::max(peak.left, std::abs(a[j]));
            peak.right = std::max(peak.right, std::abs(b[j]));
        }
        capture(context.outputs, mix.routes.size() + index, a, b);
        if (workspace.watched && group.id.value == workspace.watched) tap->other.write(a, b);
        if (group.output_line != no_delay_line) lines[group.output_line].process(a, b);
        if constexpr (Parallel) {
            store_port(0, a, b);
        } else {
            for (std::size_t j = 0; j < left.size(); ++j) {
                left[j] += a[j];
                right[j] += b[j];
            }
        }
        if (peaks.size() > plan.tracks.size() + index) {
            auto& level = peaks[plan.tracks.size() + index];
            level.left = std::max(level.left, peak.left);
            level.right = std::max(level.right, peak.right);
        }
    }

    void master() {
        if constexpr (Parallel) sum_inputs(node_index, left, right);
        capture(context.sources, mix.routes.size() + mix.groups.size(), left, right);
        run_chain(mix.master_chain, mix.master_effects, mix.routes.size() + mix.groups.size(), left, right);
        const auto master_gain = master_level(mix, ramp.preview);
        const auto master_from = mix.master_curve.empty() ? 1.0f : curve_gain(mix.master_curve.at(behind(first, mix.latency)));
        const auto master_to = mix.master_curve.empty() ? 1.0f : curve_gain(mix.master_curve.at(behind(first + left.size(), mix.latency)));
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto gain = (smoothing ? std::lerp(ramp.master_from, master_gain, position(i)) : master_gain) *
                              std::lerp(master_from, master_to, static_cast<float>(i) / span);
            left[i] *= gain;
            right[i] *= gain;
        }
        capture(context.outputs, mix.routes.size() + mix.groups.size(), left, right);
    }

    bool run_serial() {
        const auto& execution = *mix.execution;
        if (mix.order.empty()) {
            for (std::size_t i = 0; i < workspace.active_count; ++i) track(workspace.active[i]);
            for (std::size_t index = 0; index < execution.group_order.size(); ++index)
                group(execution.group_order[index]);
        } else {
            const auto active = std::span(workspace.active).first(workspace.active_count);
            for (const auto entry : execution.serial_order) {
                if (entry == execution.master_node) continue;
                if (entry >= mix.routes.size()) group(entry - mix.routes.size());
                else if (std::ranges::binary_search(active, static_cast<std::uint16_t>(entry)))
                    track(static_cast<std::uint16_t>(entry));
            }
        }
        master();
        if (!timing_valid) {
            // ADR-031: a processor whose latency changed misaligns every compensated edge. Suppress the block.
            std::ranges::fill(left, 0.0f);
            std::ranges::fill(right, 0.0f);
        }
        return timing_valid;
    }

    void execute_node(std::uint32_t node_id) {
        node_index = node_id;
        const auto& entry = mix.execution->nodes[node_id];
        if (entry.kind == MixNodeKind::track) track(static_cast<std::uint16_t>(entry.index));
        else if (entry.kind == MixNodeKind::group) group(entry.index);
        else master();
    }
};

struct ReferenceWork {
    MixNodeScratch& node;
    bool realtime;
    std::uint64_t callback, available_nanos;
    std::span<const float> live_left, live_right;
    std::uint16_t live_channel;
    std::span<const float* const> inputs;
    std::size_t input_offset;
    std::span<StereoBlock> outputs, sources;
    std::vector<std::uint16_t>& first;
    std::vector<std::uint16_t>& active;
    std::vector<std::uint16_t>& next;
    std::vector<std::uint32_t>& voice;
    std::vector<StereoBlock>& buses;
    std::array<float, playback_block>& mono;
    std::array<float, playback_block>& right;
    std::array<float, playback_block>& edge_left;
    std::array<float, playback_block>& edge_right;
    std::array<float, playback_block>& send_left;
    std::array<float, playback_block>& send_right;
    std::array<float, playback_block>& dry_left;
    std::array<float, playback_block>& dry_right;

    ReferenceWork(MixScratch& context, MixWorkspace& workspace)
        : node(workspace.workers[0]), realtime(context.realtime), callback(context.callback),
          available_nanos(context.available_nanos), live_left(context.live_left), live_right(context.live_right),
          live_channel(context.live_channel), inputs(context.inputs), input_offset(context.input_offset),
          outputs(context.outputs), sources(context.sources), first(workspace.first), active(workspace.active),
          next(workspace.next), voice(workspace.voice), buses(workspace.buses), mono(node.mono), right(node.right),
          edge_left(node.edge_left), edge_right(node.edge_right), send_left(node.send_left), send_right(node.send_right),
          dry_left(node.dry_left), dry_right(node.dry_right) {
        node.deadline = context.deadline;
    }
};

struct ParallelMixContext {
    const PlaybackPlan* plan;
    const MixPlan* mix;
    MixScratch* scratch;
    MixWorkspace* workspace;
    std::uint64_t first, last;
    std::span<float> left, right;
    std::span<StereoLevel> peaks;
    const MixRamp* ramp;
    EffectTap* tap;
};

void run_parallel_node(void* raw, unsigned worker, std::uint32_t index) noexcept {
    auto& context = *static_cast<ParallelMixContext*>(raw);
    auto& workspace = *context.workspace;
    const auto scratch = worker < workspace.workers.size() ? worker : 0;
    CompiledMix<true> executor(*context.plan, *context.mix, *context.scratch, workspace,
        workspace.workers[scratch], context.first, context.last, context.left, context.right,
        context.peaks, *context.ramp, context.tap, index);
    executor.execute_node(index);
    workspace.node_valid[index] = executor.timing_valid ? 1 : 0;
}

// Threshold from measured crossover (ADR-150): the static off-callback work score keeps four to
// eight almost idle tracks, short sample hits and sparse three-track songs serial, while sustained
// polyphonic or insert-heavy mixes with at least two active track nodes use the scheduler. The
// pool still participates when its worker slot is the calling thread alone, so the contribution/sum
// path is exercised for every worker count.
constexpr std::uint64_t parallel_work_threshold = 25;
bool should_schedule_parallel(const MixWorkspace& workspace, const MixPool& pool) noexcept {
    (void)pool;
    return workspace.active_count >= 2 && workspace.schedule_work >= parallel_work_threshold;
}

bool mix_stereo_compiled(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t first, std::span<float> left,
                         std::span<float> right, MixScratch& workspace_context, std::span<StereoLevel> peaks,
                         const MixRamp& ramp, EffectTap* tap, MixPool* pool) noexcept {
    const ScopedSubnormalGuard subnormal_guard;
    std::ranges::fill(left, 0.0f);
    std::ranges::fill(right, 0.0f);
    const auto end = plan.frames + mix.latency;
    if (first >= end) return true;
    if (!mix.workspace) return true;
    auto& workspace = *mix.workspace;
    struct ProcessorBlock {
        const PlaybackPlan& source;
        explicit ProcessorBlock(const PlaybackPlan& schedule) noexcept : source(schedule) {
            for (const auto& track : source.processors) track.lane->begin_block();
            for (const auto& lane : source.effect_lanes) lane->begin_block();
        }
        ~ProcessorBlock() {
            for (const auto& track : source.processors) track.lane->end_block();
            for (const auto& lane : source.effect_lanes) lane->end_block();
        }
    } processor_block(plan);
    if (workspace_context.available_nanos)
        for (const auto& load : mix.loads) load->begin(workspace_context.callback, workspace_context.available_nanos);
    const auto last = first + std::min<std::uint64_t>(left.size(), end - first);
    if (pool && pool->workers() <= workspace.workers.size()) {
        // The static work score already keeps light mixes on the plain serial path without the
        // parallel preparation bookkeeping; a saved CPU-boundary prepare is measurable for idle tracks.
        if (workspace.schedule_work < parallel_work_threshold) {
            pool->record_serial();
            CompiledMix<false> serial{plan, mix, workspace_context, workspace, workspace.workers[0], first, last,
                                      left, right, peaks, ramp, tap};
            serial.prepare();
            return serial.run_serial();
        }
        CompiledMix<true> preparation{plan, mix, workspace_context, workspace, workspace.workers[0], first, last,
                                      left, right, peaks, ramp, tap};
        preparation.prepare();
        if (should_schedule_parallel(workspace, *pool)) {
            ParallelMixContext context{&plan, &mix, &workspace_context, &workspace, first, last, left, right,
                                       peaks, &ramp, tap};
            if (pool->run(*mix.execution, workspace.node_active, &context, run_parallel_node, workspace_context.deadline)) {
                bool valid = true;
                for (std::size_t i = 0; i < workspace.node_valid.size(); ++i)
                    if (workspace.node_active[i] && !workspace.node_valid[i]) {
                        valid = false;
                        break;
                    }
                if (!valid) {
                    std::ranges::fill(left, 0.0f);
                    std::ranges::fill(right, 0.0f);
                }
                return valid;
            }
            pool->record_serial();
        } else {
            pool->record_serial();
            CompiledMix<false> serial{plan, mix, workspace_context, workspace, workspace.workers[0], first, last,
                                      left, right, peaks, ramp, tap};
            return serial.run_serial();
        }
    } else if (pool) {
        pool->record_serial();
    }
    CompiledMix<false> run{plan, mix, workspace_context, workspace, workspace.workers[0], first, last,
                           left, right, peaks, ramp, tap};
    run.prepare();
    return run.run_serial();
}

} // namespace

bool mix_stereo(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t first, std::span<float> left,
                std::span<float> right, MixScratch& work, std::span<StereoLevel> peaks, const MixRamp& ramp,
                EffectTap* tap, MixPool* pool) noexcept {
    return mix_stereo_compiled(plan, mix, first, left, right, work, peaks, ramp, tap, pool);
}

bool mix_stereo_reference(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t first, std::span<float> left,
                          std::span<float> right, MixScratch& work, std::span<StereoLevel> peaks, const MixRamp& ramp,
                          EffectTap* tap) noexcept {
    if (!mix.workspace) return false;
    ReferenceWork legacy(work, *mix.workspace);
    return mix_stereo_reference_impl<false>(plan, mix, first, left, right, legacy, peaks, ramp, tap, nullptr);
}

bool mix_stereo_profiled(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t first, std::span<float> left,
                         std::span<float> right, MixScratch& work, MixProfile& profile,
                         std::span<StereoLevel> peaks, const MixRamp& ramp, EffectTap* tap) noexcept {
    if (!mix.workspace) return false;
    ReferenceWork legacy(work, *mix.workspace);
    return mix_stereo_reference_impl<true>(plan, mix, first, left, right, legacy, peaks, ramp, tap, &profile);
}


Tick playback_tick(const PlaybackPlan& plan, std::uint64_t frame) noexcept {
    if (frame >= plan.frames) return plan.length;
    return std::min(plan.length, plan.timing.tick({frame}));
}

GluedAudio glue_regions(const Project& project, std::span<const AudioRegion> regions) {
    if (regions.empty()) throw Error(ErrorCode::invalid, "Select audio items to glue");
    GluedAudio glued;
    glued.start = std::ranges::min(regions, {}, [](const AudioRegion& r) { return r.start.value; }).start;
    for (const auto& region : regions) {
        const auto* asset = find_asset(project, region.asset);
        if (!asset || !asset->content) throw Error(ErrorCode::invalid, "Glued items need available audio");
        const auto& meta = asset->content->metadata();
        if (glued.rate && glued.rate != meta.rate) throw Error(ErrorCode::invalid, "Glued items must share one sample rate");
        glued.rate = meta.rate;
        glued.channels = std::max(glued.channels, meta.channels);
    }
    const TempoIndex clock(project.tempos, glued.rate);
    const auto origin = clock.frame(glued.start).value;
    std::uint64_t frames = 0;
    for (const auto& region : regions) frames = std::max(frames, clock.frame(region.start).value - origin + played_frames(region));
    if (frames * glued.channels > max_audio_asset_samples) throw Error(ErrorCode::limit, "Glued audio exceeds the asset size limit");
    glued.samples.assign(static_cast<std::size_t>(frames * glued.channels), 0.0f);
    for (const auto& region : regions) {
        if (region.muted) continue;
        const auto& content = *find_asset(project, region.asset)->content;
        const auto& meta = content.metadata();
        const auto prepared = stretch_region(region, find_asset(project, region.asset)->content);
        const auto samples = prepared ? std::span<const float>(*prepared) : content.samples();
        const auto offset = prepared ? 0 : region.offset, played = played_frames(region);
        const auto begin = clock.frame(region.start).value - origin;
        const auto gain = linear_gain(region.gain) * linear_gain(region.take_gain);
        for (std::uint64_t at = 0; at < played; ++at) {
            const auto source = region.reversed ? offset + played - 1 - at : offset + at;
            auto level = gain;
            const auto to_end = played - at;
            if (at < region.fade_in)
                level *= std::sin(std::numbers::pi_v<float> * 0.5f * static_cast<float>(at) / static_cast<float>(region.fade_in));
            if (to_end <= region.fade_out)
                level *= std::sin(std::numbers::pi_v<float> * 0.5f * static_cast<float>(to_end) / static_cast<float>(region.fade_out));
            for (unsigned side = 0; side < glued.channels; ++side)
                glued.samples[(begin + at) * glued.channels + side] +=
                    samples[source * meta.channels + std::min(side, meta.channels - 1)] * level;
        }
    }
    return glued;
}

int normalized_take_gain(const Project& project, const AudioRegion& region, int target) {
    const auto* asset = find_asset(project, region.asset);
    if (!asset || !asset->content) throw Error(ErrorCode::invalid, "Normalizing needs available audio");
    // Shares the level read that the public queries report (API-009).
    return normalization_take_gain(measure_levels(*asset->content, region.offset, region.frames).peak, target);
}

} // namespace kj
