#include <kj/channel_render.hpp>

#include "production_render.hpp"

#include <kj/memory_budget.hpp>
#include <kj/wave_export.hpp>

#include <algorithm>
#include <limits>
#include <set>

namespace kj {
namespace {

constexpr double silence = 1.5849e-5; // -96 dBFS, where 16 bits end.

// A group, or a parent track with the same ID as an output (ADR-091).
bool plays_into(const Track& track, std::uint64_t channel) {
    return track.output.value == channel || (channel && find_send(track, {channel}));
}

const Track* track_of(const Project& project, std::uint64_t id) {
    const auto found = std::ranges::find(project.tracks, TrackId{id}, &Track::id);
    return found == project.tracks.end() ? nullptr : &*found;
}

const Group* group_of(const Project& project, std::uint64_t id) {
    const auto found = std::ranges::find(project.groups, GroupId{id}, &Group::id);
    return found == project.groups.end() ? nullptr : &*found;
}

struct Extent {
    Tick start{max_tick}, end{};
    void add(Tick from, Tick to) {
        start = std::min(start, from);
        end = std::max(end, to);
    }
    bool empty() const { return end <= start; }
};

void add_track(Extent& extent, const Project& project, const Track& track) {
    for (const auto& clip : track.clips) extent.add(clip.start, {clip.start.value + clip.length.value});
    for (const auto& region : track.regions) extent.add(region.start, region_end(project, region));
    for (const auto& placement : project.pattern_placements) {
        const auto* pattern = find_pattern(project, placement.pattern);
        if (pattern && std::ranges::find(pattern->lanes, track.id, &PatternLane::track) != pattern->lanes.end())
            extent.add(placement.start, {placement.start.value + pattern->length.value});
    }
}

Extent chosen_extent(const Project& project, const Track& track, const std::vector<std::uint64_t>& items) {
    Extent extent;
    for (const auto id : items) {
        const auto clip = std::ranges::find(track.clips, ClipId{id}, &MidiClip::id);
        const auto region = std::ranges::find(track.regions, AudioRegionId{id}, &AudioRegion::id);
        if (clip != track.clips.end()) extent.add(clip->start, {clip->start.value + clip->length.value});
        else if (region != track.regions.end()) extent.add(region->start, region_end(project, *region));
        else throw Error(ErrorCode::missing, "Clip or audio item " + std::to_string(id) + " is not on this track");
    }
    return extent;
}

// Stereo frames that still fit in memory beside the recordings of the project, and in one WAV file. A quarter of the budget
// is always there for a result, because a session that fills the budget plays the rest from the disk (ADR-130).
std::uint64_t free_frames(const Project& project) {
    std::set<const AudioAssetContent*> seen;
    std::uint64_t used{};
    for (const auto& asset : project.assets)
        if (asset.content && seen.insert(asset.content.get()).second) used += asset.content->memory_bytes();
    constexpr std::uint64_t stored = 2 * sizeof(float), loaded = stored + 1; // The peak cache takes half a byte per frame.
    const auto budget = audio_memory_budget();
    return std::min<std::uint64_t>(std::max(budget / 4, budget - std::min(used, budget)) / loaded, (max_audio_asset_bytes - 44) / stored);
}

void drop_insert_automation(std::vector<Automation>& lanes) { std::erase_if(lanes, [](const Automation& lane) { return lane.slot.value != 0; }); }

// The project with only what the channel needs to sound as it does in the mix: itself, the tracks that play into it and
// whatever drives the keys of their effects. Other tracks stay in place, empty, so that a missing plug-in elsewhere or
// the cost of a large song never matters.
Project isolate(const Project& source, const ChannelRenderRequest& request) {
    Project project = source;
    for (auto& track : project.tracks) track.mix.solo = false;
    if (!request.channel) {
        if (request.before_effects) {
            project.master_inserts.clear();
            drop_insert_automation(project.master_automation);
        }
        return project;
    }
    const auto dry = [&](std::uint64_t id) { return request.before_effects && id == request.channel; };
    std::set<std::uint64_t> needed;
    std::vector<std::uint64_t> open{request.channel};
    while (!open.empty()) {
        const auto id = open.back();
        open.pop_back();
        if (!needed.insert(id).second) continue;
        const auto* track = track_of(project, id);
        const auto* group = track ? nullptr : group_of(project, id);
        if (track || group)
            for (const auto& member : project.tracks)
                if (plays_into(member, id)) open.push_back(member.id.value);
        if (dry(id) || (!track && !group)) continue;
        for (const auto& insert : track ? sounding(track->inserts, track->effects_bypass) : sounding(group->inserts, group->effects_bypass))
            if (insert.key.channel) open.push_back(insert.key.channel);
    }
    // Tracks that only lend their notes to an effect keep them and stay silent.
    std::set<std::uint64_t> played;
    const auto plays = [&](std::uint64_t id, const std::vector<Insert>& inserts, bool bypass) {
        if (dry(id) || !needed.contains(id)) return;
        for (const auto& insert : sounding(inserts, bypass)) if (insert.notes.value) played.insert(insert.notes.value);
    };
    for (const auto& track : project.tracks) plays(track.id.value, track.inserts, track.effects_bypass);
    for (const auto& group : project.groups) plays(group.id.value, group.inserts, group.effects_bypass);
    for (auto& track : project.tracks) {
        const auto id = track.id.value;
        if (id == request.channel) {
            track.mix.mute = false;
            track.output = {}; // Nothing after the channel matters, and a muted parent would silence it.
        }
        if (!needed.contains(id)) {
            if (!played.contains(id)) track.clips.clear();
            track.regions.clear();
            track.automation.clear();
            track.instrument = audio_only_device;
        }
        if (dry(id) || !needed.contains(id)) {
            track.inserts.clear();
            drop_insert_automation(track.automation);
        }
    }
    for (auto& group : project.groups)
        if (dry(group.id.value) || !needed.contains(group.id.value)) {
            group.inserts.clear();
            drop_insert_automation(group.automation);
        }
    project.master_inserts.clear();
    project.master_automation.clear();
    if (!request.items.empty()) {
        auto& track = *std::ranges::find(project.tracks, TrackId{request.channel}, &Track::id);
        const auto unchosen = [&](std::uint64_t id) { return std::ranges::find(request.items, id) == request.items.end(); };
        std::erase_if(track.clips, [&](const MidiClip& clip) { return unchosen(clip.id.value); });
        std::erase_if(track.regions, [&](const AudioRegion& region) { return unchosen(region.id.value); });
        for (auto& pattern : project.patterns)
            std::erase_if(pattern.lanes, [&](const PatternLane& lane) { return lane.track == track.id; });
    }
    return project;
}

} // namespace

TickRange channel_render_range(const Project& project, const ChannelRenderRequest& request) {
    if (request.sample_rate < render_min_rate || request.sample_rate > render_max_rate)
        throw Error(ErrorCode::invalid, "Sample rate must lie between 8000 and 192000 Hz");
    const auto* track = request.channel ? track_of(project, request.channel) : nullptr;
    const auto* group = request.channel && !track ? group_of(project, request.channel) : nullptr;
    if (request.channel && !track && !group) throw Error(ErrorCode::missing, "The track or group does not exist");
    if (!request.items.empty() && !track) throw Error(ErrorCode::invalid, "Clips and items can be chosen on one track only");
    const auto extent = playback_extent(project);
    Extent played;
    if (!request.items.empty()) played = chosen_extent(project, *track, request.items);
    else if (track || group) {
        // Children come after their parent, so one pass finds those of children too.
        std::set<std::uint64_t> channels{request.channel};
        for (const auto& member : project.tracks) {
            const bool feeds = track ? plays_into_parent(member) && channels.contains(member.parent.value) : plays_into(member, group->id.value);
            if (member.id.value != request.channel && !feeds) continue;
            channels.insert(member.id.value);
            add_track(played, project, member);
        }
        // A group also hears the children of the tracks that feed it.
        if (group)
            for (const auto& member : project.tracks)
                if (plays_into_parent(member) && channels.contains(member.parent.value) && channels.insert(member.id.value).second)
                    add_track(played, project, member);
    } else played.add({}, extent);
    if (played.empty()) throw Error(ErrorCode::invalid, "There is nothing to render on this channel");
    const auto ticks = request.range.value_or(TickRange{played.start, std::min(played.end, extent)});
    if (ticks.start.value < 0 || ticks.end <= ticks.start) throw Error(ErrorCode::invalid, "Invalid tick range");
    if (request.range) require_render_extent(ticks, project);
    else require_render_extent(ticks, extent);
    const TempoIndex timing{project.tempos, request.sample_rate};
    const auto frames = timing.frame(ticks.end).value - timing.frame(ticks.start).value;
    if (!frames) throw Error(ErrorCode::invalid, "Render range must contain at least one frame");
    if (const auto free = free_frames(project); frames > free)
        throw Error(ErrorCode::limit, "This render lasts " + std::to_string(frames / request.sample_rate) +
                    " seconds, and there is room for " + std::to_string(free / request.sample_rate) +
                    " more at this sample rate. Choose a shorter range or remove unused audio");
    return ticks;
}

ChannelRender render_channel(const Project& source, const ChannelRenderRequest& request, const DeviceCatalog& devices,
                             std::stop_token stop, const std::function<void(ChannelRenderProgress)>& progress) {
    ChannelRender result;
    result.ticks = channel_render_range(source, request);
    result.sample_rate = request.sample_rate;
    const auto most = free_frames(source);
    const auto project = isolate(source, request);
    RenderConfig config{request.sample_rate, result.ticks, true, request.domain, request.tail};
    config.extent = std::max(playback_extent(source), result.ticks.end);
    const auto render = prepare_production_render(project, config, devices, false, stop);
    const auto channels = render.plan.tracks.size(), groups = render.mix.groups.size();

    // Where the channel is in the mix, and how far its signal trails the arrangement there.
    auto node = channels + groups;
    std::uint64_t latency = request.before_effects ? render.mix.master_input_latency : render.mix.latency;
    if (const auto* track = request.channel ? track_of(project, request.channel) : nullptr) {
        node = static_cast<std::size_t>(std::ranges::find(render.plan.tracks, track->id) - render.plan.tracks.begin());
        if (node == channels) throw Error(ErrorCode::invalid, "This track is silent in the chosen range");
        latency = request.before_effects ? render.mix.routes[node].input_latency : render.mix.routes[node].chain_latency;
    } else if (request.channel) {
        const auto index = static_cast<std::size_t>(
            std::ranges::find(render.mix.groups, GroupId{request.channel}, &GroupMix::id) - render.mix.groups.begin());
        const auto& group = render.mix.groups[index];
        node = channels + index;
        latency = group.input_latency + (request.before_effects ? 0 : group.chain_latency);
    }

    const auto range = render.plan.timing.frame(result.ticks.end).value - render.start;
    const auto total = render.end - render.start;
    std::vector<float> stereo;
    stereo.reserve(static_cast<std::size_t>(std::min(total, most) * 2));
    std::vector<StereoBlock> captured(channels + groups + 1);
    std::uint64_t sounding_end{}, reported{};
    bool full{};
    const auto held = [&] { return stereo.size() / 2; };
    const auto collect = [&](std::uint64_t first, std::size_t frames) {
        const auto begin = render.start + latency;
        for (std::size_t i = begin > first ? static_cast<std::size_t>(std::min<std::uint64_t>(begin - first, frames)) : 0; i < frames; ++i) {
            if (held() == most) { full = true; return; }
            const auto l = captured[node].left[i], r = captured[node].right[i];
            stereo.push_back(l);
            stereo.push_back(r);
            const auto level = std::max(std::abs(static_cast<double>(l)), std::abs(static_cast<double>(r)));
            if (level >= silence) sounding_end = held();
        }
        if (progress && held() - reported >= 4096) {
            reported = held();
            progress({std::min<std::uint64_t>(reported, total), total});
        }
    };
    ChannelObserver observer{};
    observer.block = collect;
    (request.before_effects ? observer.sources : observer.outputs) = captured;
    const auto ringing = [&] {
        return !full && sounding_end && held() - sounding_end < std::uint64_t{request.sample_rate} * wave_ring_silence_seconds;
    };
    if (progress) progress({0, total});
    process_production_mix(render, playback_block, stop, [](std::span<const float>, std::span<const float>) {}, observer, ringing);
    check_audio_stop(stop);

    auto frames = range;
    if (request.tail) {
        const auto hold = std::uint64_t{request.sample_rate} * wave_trim_hold_ms / 1000;
        frames = std::max(range, std::min<std::uint64_t>(held(), sounding_end + hold));
        const bool followed = render.ring_end > render.end && held() >= render.ring_end - render.start;
        result.tail_truncated = (full || followed) && sounding_end + hold > held();
    }
    stereo.resize(static_cast<std::size_t>(frames * 2));
    result.tail_frames = frames - range;
    bool mono = true;
    for (std::size_t i = 0; i < stereo.size(); i += 2) {
        mono = mono && stereo[i] == stereo[i + 1];
        result.peak = std::max({result.peak, std::abs(static_cast<double>(stereo[i])), std::abs(static_cast<double>(stereo[i + 1]))});
    }
    if (result.peak == 0) throw Error(ErrorCode::invalid, "The render is silent, so no audio was added");
    result.channels = mono ? 1 : 2;
    if (mono) {
        for (std::size_t i = 0; i < stereo.size() / 2; ++i) stereo[i] = stereo[2 * i];
        stereo.resize(stereo.size() / 2);
        stereo.shrink_to_fit();
    }
    result.samples = std::move(stereo);
    if (progress) progress({total, total});
    return result;
}

} // namespace kj
