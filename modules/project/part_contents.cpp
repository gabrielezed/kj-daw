#include <kj/part_contents.hpp>

#include <algorithm>
#include <tuple>
#include <utility>

namespace kj {
namespace {

auto value_of(const PlayedNote& note) { return std::tie(note.track, note.start, note.pitch, note.duration, note.velocity); }
auto place_of(const PlayedNote& note) { return std::tie(note.track, note.start, note.pitch); }
auto begin_of(const PlayedNote& note) { return std::tie(note.track, note.start); }
auto id_of(const PlayedNote& note) { return note.id; }

// IDs, groups and colours are not heard.
AudioRegion heard(const PlayedItem& item) {
    auto region = item.item;
    region.id = {};
    region.group = region.colour = 0;
    return region;
}
bool same(const PlayedNote& a, const PlayedNote& b) { return value_of(a) == value_of(b); }
bool same(const PlayedItem& a, const PlayedItem& b) { return a.track == b.track && heard(a) == heard(b); }
auto place_of(const PlayedItem& item) { return std::tuple(item.track, item.item.start, item.item.asset); }
auto begin_of(const PlayedItem& item) { return std::tie(item.track, item.item.start); }
auto id_of(const PlayedItem& item) { return item.item.id.value; }

// Takes away what two sorted lists share. `key` orders them, and `equal` decides between those with one key.
template<class Item, class Key, class Equal>
std::size_t pair_off(std::vector<Item>& a, std::vector<Item>& b, Key key, Equal equal) {
    const auto before = [&](const Item& x, const Item& y) { return key(x) < key(y); };
    std::ranges::stable_sort(a, before);
    std::ranges::stable_sort(b, before);
    std::vector<Item> left, right;
    std::size_t pairs = 0;
    auto i = a.begin(), j = b.begin();
    while (i != a.end() || j != b.end()) {
        if (j == b.end() || (i != a.end() && before(*i, *j))) left.push_back(std::move(*i++));
        else if (i == a.end() || before(*j, *i)) right.push_back(std::move(*j++));
        else if (equal(*i, *j)) { ++pairs; ++i; ++j; }
        else { left.push_back(std::move(*i++)); right.push_back(std::move(*j++)); }
    }
    a = std::move(left);
    b = std::move(right);
    return pairs;
}

template<class Item, class Value> MusicDifference::Count count(std::vector<Item>& from, std::vector<Item>& to, Value value) {
    const auto any = [](const Item&, const Item&) { return true; };
    pair_off(from, to, value, [](const Item& a, const Item& b) { return same(a, b); });
    MusicDifference::Count result;
    // A copy has IDs of its own, so what is left at the same place is the same thing with another value.
    result.changed = pair_off(from, to, [](const Item& item) { return id_of(item); }, any);
    result.changed += pair_off(from, to, [](const Item& item) { return place_of(item); }, any);
    result.changed += pair_off(from, to, [](const Item& item) { return begin_of(item); }, any);
    result.added = to.size();
    result.removed = from.size();
    return result;
}

} // namespace

PartContent playing_content(const Project& project, const Part& part) {
    PartContent content;
    const auto inside = [&](Tick at) { return at >= part.start && at < part.end(); };
    if (part.track == pattern_row) {
        for (const auto& placement : project.pattern_placements)
            if (inside(placement.start)) content.placements.push_back(placement);
        return content;
    }
    const auto track = std::ranges::find(project.tracks, part.track, &Track::id);
    if (track == project.tracks.end()) return content;
    for (const auto& clip : track->clips) if (inside(clip.start)) content.clips.push_back(clip);
    for (const auto& region : track->regions) if (inside(region.start)) content.regions.push_back(region);
    for (const auto* list : {&track->automation, &track->asleep})
        for (auto lane : *list) {
            if (instrument_parameter(lane).empty()) continue;
            std::erase_if(lane.points, [&](const AutomationPoint& point) { return !inside(point.at); });
            if (!lane.points.empty()) content.automation.push_back(std::move(lane));
        }
    return content;
}

PartContent content_of(const Project& project, const Part& part, VariantId variant) {
    if (part.active == variant) return playing_content(project, part);
    for (const auto wanted : {variant, VariantId{}})
        if (const auto found = std::ranges::find(part.versions, wanted, &PartVersion::variant); found != part.versions.end()) return found->content;
    return playing_content(project, part); // Original plays, and it is what stands in for the variant.
}

void collect_music(const Project& project, TrackId track, const PartContent& content, Tick start, Tick end, PlayedMusic& music) {
    const auto inside = [&](Tick at) { return at >= start && at < end; };
    const auto play = [&](TrackId on, const MidiSource& source, Tick from) {
        for (const auto& note : source.notes)
            if (const Tick at{from.value + note.data.start.value}; inside(at))
                music.notes.push_back({note.id.value, on, at, note.data.duration, static_cast<int>(note.data.pitch), static_cast<int>(note.data.velocity)});
        for (const auto& lane : source.controls)
            for (const auto& point : lane.points)
                if (const Tick at{from.value + point.at.value}; inside(at))
                    music.controls.push_back({on, control_name(lane.control), at, point.value, point.curve});
    };
    for (const auto& clip : content.clips) {
        const auto stored = std::ranges::find(content.sources, clip.source, &MidiSource::id);
        if (const auto* source = stored != content.sources.end() ? &*stored : find_source(project, clip.source)) play(track, *source, clip.start);
    }
    for (const auto& region : content.regions)
        if (inside(region.start)) music.items.push_back({track, region, region_end(project, region)});
    for (const auto& lane : content.automation)
        for (const auto& point : lane.points)
            if (inside(point.at)) music.automation.push_back({track, lane.instrument + ' ' + lane.parameter, point.at, point.value, point.curve});
    for (const auto& placement : content.placements)
        if (const auto* pattern = find_pattern(project, placement.pattern))
            for (const auto& lane : pattern->lanes)
                if (const auto* source = find_source(project, lane.source)) play(lane.track, *source, placement.start);
}

bool MusicDifference::none() const {
    const auto zero = [](const Count& count) { return !count.added && !count.removed && !count.changed; };
    return zero(notes) && zero(items) && !controls && !automation;
}

MusicDifference music_difference(PlayedMusic from, PlayedMusic to) {
    MusicDifference result;
    result.notes = count(from.notes, to.notes, [](const PlayedNote& note) { return value_of(note); });
    result.items = count(from.items, to.items, [](const PlayedItem& item) { return place_of(item); });
    const auto differ = [](std::vector<PlayedPoint>& a, std::vector<PlayedPoint>& b) {
        std::ranges::sort(a);
        std::ranges::sort(b);
        return a != b;
    };
    result.controls = differ(from.controls, to.controls);
    result.automation = differ(from.automation, to.automation);
    return result;
}

std::string in_words(const MusicDifference& difference) {
    std::string words;
    const auto add = [&](const std::string& piece) { words += (words.empty() ? "" : ", ") + piece; };
    const auto say = [&](const MusicDifference::Count& count, const std::string& one, const std::string& many) {
        const auto name = [&](std::size_t number) { return std::to_string(number) + " " + (number == 1 ? one : many); };
        if (count.added) add("+" + name(count.added));
        if (count.removed) add("-" + name(count.removed));
        if (count.changed) add(name(count.changed) + " changed");
    };
    say(difference.notes, "note", "notes");
    say(difference.items, "recording", "recordings");
    if (difference.controls) add("MIDI controls");
    if (difference.automation) add("instrument automation");
    return words;
}

std::string song_changes(const Project& before, const Project& after) {
    if (before == after) return {};
    std::string words;
    const auto add = [&](const std::string& piece) { if (!piece.empty()) words += (words.empty() ? "" : ", ") + piece; };
    const auto only_in = [](const auto& a, const auto& b) {
        std::vector<std::string> names;
        for (const auto& each : a)
            if (std::ranges::none_of(b, [&](const auto& other) { return other.id == each.id; })) names.push_back(each.name);
        return names;
    };
    const auto say = [&](const char* sign, const std::vector<std::string>& names, const char* many) {
        if (names.size() == 1) add(sign + names.front());
        else if (!names.empty()) add(sign + std::to_string(names.size()) + many);
    };
    say("+", only_in(after.tracks, before.tracks), " tracks");
    say("-", only_in(before.tracks, after.tracks), " tracks");
    say("+", only_in(after.groups, before.groups), " groups");
    say("-", only_in(before.groups, after.groups), " groups");

    const auto music = [](const Project& project) {
        PlayedMusic played;
        const auto collect = [&](TrackId track) {
            Part whole;
            whole.track = track;
            whole.length = {max_tick};
            collect_music(project, track, playing_content(project, whole), {}, {max_tick}, played);
        };
        for (const auto& track : project.tracks) collect(track.id);
        collect(pattern_row);
        return played;
    };
    add(in_words(music_difference(music(before), music(after))));

    const auto sound = [](Track track) {
        std::erase_if(track.automation, [](const Automation& lane) { return !instrument_parameter(lane).empty(); });
        track.clips.clear();
        track.regions.clear();
        track.asleep.clear();
        track.name.clear();
        track.parent = {};
        track.role = {};
        track.input = {};
        track.midi = {};
        track.instrument_tags = {};
        track.mix.solo = false;
        return track;
    };
    std::vector<std::string> changed;
    for (const auto& track : after.tracks)
        if (const auto was = std::ranges::find(before.tracks, track.id, &Track::id); was != before.tracks.end() && sound(*was) != sound(track))
            changed.push_back(track.name);
    for (auto group : after.groups)
        if (const auto was = std::ranges::find(before.groups, group.id, &Group::id); was != before.groups.end()) {
            const auto name = std::exchange(group.name, was->name);
            if (group != *was) changed.push_back(name);
        }
    const auto master = [](const Project& project) {
        return std::tie(project.master_gain, project.master_inserts, project.master_automation, project.master_effects_bypass);
    };
    if (master(before) != master(after)) changed.push_back("the master");
    say("sound of ", changed, " channels");
    if (before.tempos != after.tempos || before.meters != after.meters) add("tempo");
    if (before.markers != after.markers) add("sections");
    if (before.part_variants != after.part_variants) add("variants");
    return words;
}

} // namespace kj
