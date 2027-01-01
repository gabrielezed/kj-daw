#include "combine_versions.hpp"

#include <kj/part_contents.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <array>
#include <iterator>
#include <map>
#include <set>

namespace kj {
namespace {

bool inside(const VersionPlace& place, Tick at) { return at >= place.start && at < place.end; }

Track* track_in(Project& project, TrackId id) {
    const auto found = std::ranges::find(project.tracks, id, &Track::id);
    return found == project.tracks.end() ? nullptr : &*found;
}

template<class Item> void replace_items(std::vector<Item>& to, const std::vector<Item>& from, const VersionPlace& place) {
    std::erase_if(to, [&](const Item& item) { return inside(place, item.start); });
    std::ranges::copy_if(from, std::back_inserter(to), [&](const Item& item) { return inside(place, item.start); });
}

// The points of instrument lanes in the place. Other lanes belong to the sound.
void replace_points(std::vector<Automation>& to, const std::vector<Automation>& from, const VersionPlace& place) {
    for (auto& lane : to)
        if (!instrument_parameter(lane).empty())
            std::erase_if(lane.points, [&](const AutomationPoint& point) { return inside(place, point.at); });
    for (const auto& lane : from) {
        if (instrument_parameter(lane).empty()) continue;
        for (const auto& point : lane.points) {
            if (!inside(place, point.at)) continue;
            auto target = std::ranges::find_if(to, [&](const Automation& item) {
                return item.slot == lane.slot && item.parameter == lane.parameter && item.instrument == lane.instrument; });
            if (target == to.end()) target = to.insert(to.end(), Automation{lane.slot, lane.parameter, {}, lane.instrument});
            target->points.insert(std::ranges::lower_bound(target->points, point.at, {}, &AutomationPoint::at), point);
        }
    }
    std::erase_if(to, [](const Automation& lane) { return lane.points.empty(); });
}

} // namespace

bool has_versions(const Project& project) { return !project.part_variants.empty() || !project.kept_audio.empty(); }

bool holds(const Part& part, VariantId id) {
    return part.active == id || std::ranges::find(part.versions, id, &PartVersion::variant) != part.versions.end();
}
bool holds(const SoundPart& sound, VariantId id) {
    return sound.active == id || std::ranges::find(sound.versions, id, &SoundVersion::variant) != sound.versions.end();
}

std::vector<VersionChoice> choices_for(const Project& project, VariantId variant) {
    std::vector<VersionChoice> choices;
    const auto choose = [&](const auto& items, bool sound) {
        const bool leave = std::ranges::any_of(items, [&](const auto& item) { return item.active.value && item.active != variant; });
        if (leave) choices.push_back({sound}); // Of the version too, which comes back.
        if (variant.value && std::ranges::any_of(items, [&](const auto& item) { return holds(item, variant) && (leave || item.active != variant); }))
            choices.push_back({sound, {}, {}, {}, variant});
    };
    choose(project.sounds, true);
    choose(project.parts, false);
    return choices;
}

Project playing_version(const Project& project, VariantId variant, const DeviceCatalog& devices) {
    std::vector<Command> commands;
    for (const auto& choice : choices_for(project, variant)) {
        if (choice.sound) commands.push_back(SelectSound{{}, choice.variant});
        else commands.push_back(SelectVariant{{}, {}, {}, choice.variant});
    }
    if (commands.empty()) return project;
    const Session session(project, devices);
    return *session.preview(session.snapshot().revision, commands).state.project;
}

std::vector<Renamed> renamed(const Project& before, const Project& playing) {
    std::vector<Renamed> result;
    const auto compare = [&](const char* kind, const auto& waited, const auto& now) {
        if (waited.size() != now.size()) return;
        for (std::size_t i = 0; i < now.size(); ++i)
            if (waited[i].id != now[i].id) result.push_back({kind, waited[i].id.value, now[i].id.value});
    };
    for (const auto& part : before.parts) {
        const auto after = std::ranges::find(playing.parts, part.id, &Part::id);
        if (after == playing.parts.end()) continue;
        const auto version = std::ranges::find(part.versions, after->active, &PartVersion::variant);
        if (version == part.versions.end()) continue; // It played before too.
        const auto& waited = version->content;
        const auto now = playing_content(playing, *after); // In the order in which it waited.
        compare("clip", waited.clips, now.clips);
        compare("audioItem", waited.regions, now.regions);
        compare("patternPlacement", waited.placements, now.placements);
        std::set<SourceId> seen;
        for (std::size_t i = 0; i < waited.clips.size() && waited.clips.size() == now.clips.size(); ++i) {
            const auto stored = std::ranges::find(waited.sources, waited.clips[i].source, &MidiSource::id);
            const auto* source = find_source(playing, now.clips[i].source);
            if (stored == waited.sources.end() || !source || !seen.insert(stored->id).second) continue;
            if (stored->id != source->id) result.push_back({"source", stored->id.value, source->id.value});
            compare("note", stored->notes, source->notes);
        }
    }
    return result;
}

void restore_ids(Project& project, const std::vector<Renamed>& renames) {
    std::map<std::pair<std::string, std::uint64_t>, std::uint64_t> ids;
    for (const auto& item : renames) {
        ids.emplace(std::pair(item.kind, item.waited), elsewhere_id + item.waited);
        ids[{item.kind, item.now}] = item.waited;
    }
    const auto change = [&](const char* kind, auto& id) {
        if (const auto found = ids.find({kind, id.value}); found != ids.end()) id.value = found->second;
    };
    for (auto& source : project.sources) {
        change("source", source.id);
        for (auto& note : source.notes) change("note", note.id);
    }
    std::ranges::sort(project.sources, {}, &MidiSource::id);
    for (auto& track : project.tracks) {
        for (auto& clip : track.clips) {
            change("clip", clip.id);
            change("source", clip.source);
        }
        for (auto& region : track.regions) change("audioItem", region.id);
    }
    for (auto& pattern : project.patterns)
        for (auto& lane : pattern.lanes) change("source", lane.source);
    for (auto& placement : project.pattern_placements) change("patternPlacement", placement.id);
    // One that only versions that wait play is not in this song.
    std::erase_if(project.sources, [&](const MidiSource& source) {
        return source.id.value >= elsewhere_id &&
               std::ranges::none_of(project.tracks, [&](const Track& track) {
                   return std::ranges::find(track.clips, source.id, &MidiClip::source) != track.clips.end(); }) &&
               std::ranges::none_of(project.patterns, [&](const Pattern& pattern) {
                   return std::ranges::find(pattern.lanes, source.id, &PatternLane::source) != pattern.lanes.end(); });
    });
}

bool same_content(const Project& a, const Project& b, VariantId variant) {
    const auto held = [&](const auto& items) {
        std::vector<std::pair<decltype(&items.front()), decltype(&items.front().versions.front())>> result;
        for (const auto& item : items)
            if (const auto version = std::ranges::find(item.versions, variant, [](const auto& entry) { return entry.variant; }); version != item.versions.end())
                result.emplace_back(&item, &*version);
        return result;
    };
    const auto shared = [](const Project& project, const PartContent& content) {
        std::vector<MidiSource> sources;
        for (const auto& clip : content.clips)
            if (!std::ranges::binary_search(content.sources, clip.source, {}, &MidiSource::id))
                if (const auto* source = find_source(project, clip.source)) sources.push_back(*source);
        return sources;
    };
    return std::ranges::equal(held(a.parts), held(b.parts), [&](const auto& x, const auto& y) {
               return x.first->track == y.first->track && x.first->start == y.first->start && x.first->length == y.first->length &&
                      x.second->content == y.second->content && shared(a, x.second->content) == shared(b, y.second->content); }) &&
           std::ranges::equal(held(a.sounds), held(b.sounds), [](const auto& x, const auto& y) {
               return x.first->channel == y.first->channel && x.second->content == y.second->content; });
}

std::vector<VersionPlace> places_of(const Project& project, VariantId variant) {
    std::vector<VersionPlace> places; // Parts are in order, so those that touch follow each other.
    for (const auto& part : project.parts) {
        if (!holds(part, variant)) continue;
        if (!places.empty() && places.back().track == part.track && places.back().end == part.start) places.back().end = part.end();
        else places.push_back({part.track, part.start, part.end()});
    }
    return places;
}

std::vector<std::uint64_t> channels_of(const Project& project, VariantId variant) {
    std::vector<std::uint64_t> channels;
    for (const auto& sound : project.sounds)
        if (holds(sound, variant)) channels.push_back(sound.channel);
    return channels;
}

void take_places(Project& target, const Project& from, const Project& target_original, const Project& from_original, const std::vector<VersionPlace>& places) {
    std::set<SourceId> before, wanted;
    for (const auto& place : places) {
        if (place.track == pattern_row) {
            replace_items(target.pattern_placements, from.pattern_placements, place);
            continue;
        }
        auto* to = track_in(target, place.track);
        const auto source = std::ranges::find(from.tracks, place.track, &Track::id);
        if (!to || source == from.tracks.end()) continue;
        for (const auto& clip : to->clips)
            if (inside(place, clip.start)) before.insert(clip.source);
        for (const auto& clip : source->clips)
            if (inside(place, clip.start)) wanted.insert(clip.source);
        replace_items(to->clips, source->clips, place);
        replace_items(to->regions, source->regions, place);
        replace_points(to->automation, source->automation, place);
        replace_points(to->asleep, source->asleep, place);
    }
    // A source that only these places play comes with them. One that others play too is not a matter of this version.
    std::set<SourceId> elsewhere;
    for (const auto& track : target.tracks)
        for (const auto& clip : track.clips)
            if (std::ranges::none_of(places, [&](const VersionPlace& place) { return place.track == track.id && inside(place, clip.start); }))
                elsewhere.insert(clip.source);
    for (const auto& pattern : target.patterns)
        for (const auto& lane : pattern.lanes) elsewhere.insert(lane.source);
    // What Original holds under this ID, or another version beside it, has been compared there. Otherwise it is this version
    // that had the source, even if theirs put it into Original too.
    std::erase_if(elsewhere, [&](SourceId id) {
        const auto* now = find_source(target, id);
        return wanted.contains(id) && std::ranges::none_of(std::array{id.value, elsewhere_id + id.value}, [&](std::uint64_t form) {
            const auto* original = find_source(target_original, SourceId{form});
            if (!now || !original || !find_source(from_original, SourceId{form})) return false;
            auto same = *original;
            same.id = id;
            for (auto& note : same.notes) note.id.value %= elsewhere_id;
            return *now == same;
        });
    });
    std::erase_if(target.sources, [&](const MidiSource& source) {
        return !elsewhere.contains(source.id) && (before.contains(source.id) || wanted.contains(source.id)); });
    for (const auto id : wanted)
        if (!find_source(target, id))
            if (const auto* source = find_source(from, id))
                target.sources.insert(std::ranges::lower_bound(target.sources, id, {}, &MidiSource::id), *source);
}

void take_sounds(Project& target, const Project& from, const Project& from_original, const std::vector<std::uint64_t>& channels) {
    for (const auto channel : channels) {
        if (!channel) {
            target.master_gain = from.master_gain;
            target.master_inserts = from.master_inserts;
            target.master_effects_bypass = from.master_effects_bypass;
            target.master_automation = from.master_automation;
            continue;
        }
        const auto group = std::ranges::find(target.groups, GroupId{channel}, &Group::id);
        const auto from_group = std::ranges::find(from.groups, GroupId{channel}, &Group::id);
        if (group != target.groups.end() && from_group != from.groups.end()) {
            group->gain = from_group->gain;
            group->inserts = from_group->inserts;
            group->effects_bypass = from_group->effects_bypass;
            group->automation = from_group->automation;
        }
        auto* to = track_in(target, {channel});
        const auto track = std::ranges::find(from.tracks, TrackId{channel}, &Track::id);
        if (!to || track == from.tracks.end()) continue;
        to->instrument = track->instrument;
        to->instrument_tags = track->instrument_tags;
        to->mix.gain = track->mix.gain;
        to->mix.pan = track->mix.pan;
        to->mix.inverted = track->mix.inverted;
        to->output = track->output;
        to->sends = track->sends;
        to->inserts = track->inserts;
        to->effects_bypass = track->effects_bypass;
        // Instrument lanes belong to the music. They sound only here when Original has another instrument.
        const auto original = std::ranges::find(from_original.tracks, TrackId{channel}, &Track::id);
        const bool own = original != from_original.tracks.end() && original->instrument.type != track->instrument.type;
        const auto taken = [&](const Automation& lane) { return own || instrument_parameter(lane).empty(); };
        std::erase_if(to->automation, taken);
        std::ranges::copy_if(track->automation, std::back_inserter(to->automation), taken);
    }
}

} // namespace kj
