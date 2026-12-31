#include "part_versions.hpp"
#include "curve_cut.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

namespace kj {
namespace {

bool inside(const Part& part, Tick at) { return at >= part.start && at < part.end(); }

struct SourceHalves { MidiSource left, right; };

// Divides a source without changing what it plays: a note stays whole in the half where it starts. Nothing when the
// left half would keep everything.
std::optional<SourceHalves> cut_source(const MidiSource& source, std::int64_t cut) {
    SourceHalves halves{source, {{}, source.name, {source.length.value - cut}, {}}};
    auto& [left, right] = halves;
    auto sounding = cut;
    for (const auto& note : source.notes) {
        if (note.data.start.value < cut) {
            sounding = std::max(sounding, note.data.start.value + note.data.duration.value);
            continue;
        }
        auto moved = note;
        moved.data.start.value -= cut;
        right.notes.push_back(moved);
    }
    std::erase_if(left.notes, [&](const Note& note) { return note.data.start.value >= cut; });
    // A note that sounds past the cut hears its own controls until the end, and a pedal holds it.
    const bool controlled = !left.notes.empty() && std::ranges::any_of(source.controls, [&](const ControlLane& lane) {
        return lane.control == control_sustain || lane.points.back().at.value >= cut; });
    left.length = controlled ? source.length : Tick{sounding};
    if (right.notes.empty() && left.length >= source.length) return std::nullopt;
    fit_controls(left);
    for (const auto& lane : source.controls) {
        auto& points = right.controls.emplace_back(ControlLane{lane.control, {cut_points(lane.points, {cut}).point}}).points;
        points.front().at = {};
        for (const auto& point : lane.points)
            if (point.at.value > cut) points.push_back({{point.at.value - cut}, point.value, point.curve});
    }
    return halves;
}

// The tail of an audio item, which then ends at the cut. Nothing when a cut could be heard: a stretched item, or a cut
// in a fade. That item stays whole in the part where it starts.
std::optional<AudioRegion> cut_region(const Project& project, AudioRegion& item, Tick at) {
    const auto* asset = find_asset(project, item.asset);
    if (!asset || at <= item.start || item.stretch != unit_stretch || item.pitch) return std::nullopt;
    const TempoIndex clock(project.tempos, asset->metadata.rate);
    const auto cut = clock.frame(at).value - clock.frame(item.start).value;
    if (cut == 0 || cut >= item.frames || cut < item.fade_in || item.frames - cut < item.fade_out) return std::nullopt;
    auto tail = item;
    tail.start = at;
    tail.frames = item.frames - cut;
    tail.fade_in = 0;
    tail.snap = item.snap > cut ? item.snap - cut : 0;
    // A reversed head plays the end of the source window.
    auto& later = item.reversed ? item : tail;
    const auto skipped = item.reversed ? item.frames - cut : cut;
    later.offset += skipped;
    for (auto& take : later.takes) take.offset += skipped;
    item.frames = cut;
    item.fade_out = 0;
    if (item.snap >= cut) item.snap = 0;
    return tail;
}

template<class Item>
void move_inside(std::vector<Item>& from, std::vector<Item>& to, const auto& wanted) {
    const auto kept = std::ranges::stable_partition(from, [&](const Item& item) { return !wanted(item.start); });
    to.insert(to.end(), std::make_move_iterator(kept.begin()), std::make_move_iterator(kept.end()));
    from.erase(kept.begin(), kept.end());
}

// Moves the points of instrument lanes that `wanted` accepts.
void move_points(std::vector<Automation>& from, std::vector<Automation>& to, const auto& wanted) {
    for (auto& lane : from) {
        if (instrument_parameter(lane).empty()) continue;
        Automation moved{lane.slot, lane.parameter, {}, lane.instrument};
        for (const auto& point : lane.points)
            if (wanted(point.at)) moved.points.push_back(point);
        if (moved.points.empty()) continue;
        std::erase_if(lane.points, [&](const AutomationPoint& point) { return wanted(point.at); });
        to.push_back(std::move(moved));
    }
    std::erase_if(from, [](const Automation& lane) { return lane.points.empty(); });
}

} // namespace

PartEditor::PartEditor(Project& project, std::function<std::uint64_t()> entity, std::function<std::uint64_t()> hidden,
                       std::function<SourceId()> source, std::function<SourceId(MidiSource)> add_source,
                       std::function<PatternId(PatternId)> copy_pattern)
    : project_(project), entity_(std::move(entity)), hidden_(std::move(hidden)), source_(std::move(source)),
      add_source_(std::move(add_source)), copy_pattern_(std::move(copy_pattern)) {
    for (const auto& placement : project.pattern_placements) taken_.insert(placement.id.value);
    for (const auto& item : project.sources)
        for (const auto& note : item.notes) taken_.insert(note.id.value);
    for (const auto& item : project.tracks) {
        for (const auto& clip : item.clips) taken_.insert(clip.id.value);
        for (const auto& region : item.regions) taken_.insert(region.id.value);
    }
}

Track& PartEditor::track(TrackId id) { return *std::ranges::find(project_.tracks, id, &Track::id); }

MidiSource PartEditor::copy_of(MidiSource source) {
    for (auto& note : source.notes) note.id = {hidden_()};
    return source;
}

void PartEditor::cut_track(Track& track, Tick at) {
    for (std::size_t i = 0; i < track.clips.size(); ++i) {
        const auto clip = track.clips[i];
        if (clip.start >= at || clip.start.value + clip.length.value <= at.value) continue;
        auto halves = cut_source(*find_source(project_, clip.source), at.value - clip.start.value);
        if (!halves) continue;
        // Other placements of a linked source keep the original material.
        const bool shared = source_uses(project_, clip.source) > 1;
        auto tail = clip;
        tail.id = {entity_()};
        tail.start = at;
        tail.length = halves->right.length;
        track.clips[i].length = halves->left.length;
        if (shared) track.clips[i].source = add_source_(copy_of(std::move(halves->left)));
        else *find_source(project_, clip.source) = std::move(halves->left);
        tail.source = add_source_(shared ? copy_of(std::move(halves->right)) : std::move(halves->right));
        track.clips.insert(track.clips.begin() + static_cast<std::ptrdiff_t>(++i), std::move(tail));
    }
    for (std::size_t i = 0; i < track.regions.size(); ++i)
        if (auto tail = cut_region(project_, track.regions[i], at)) {
            tail->id = {entity_()};
            track.regions.insert(track.regions.begin() + static_cast<std::ptrdiff_t>(++i), std::move(*tail));
        }
}

void PartEditor::cut_content(PartContent& content, Tick at) {
    for (std::size_t i = 0; i < content.clips.size(); ++i) {
        const auto clip = content.clips[i];
        if (clip.start >= at || clip.start.value + clip.length.value <= at.value) continue;
        const auto stored = std::ranges::find(content.sources, clip.source, &MidiSource::id);
        const auto& source = stored != content.sources.end() ? *stored : *find_source(project_, clip.source);
        auto halves = cut_source(source, at.value - clip.start.value);
        if (!halves) continue;
        const bool alone = stored != content.sources.end() && std::ranges::count(content.clips, clip.source, &MidiClip::source) == 1;
        auto tail = clip;
        tail.id = {hidden_()};
        tail.start = at;
        tail.length = halves->right.length;
        content.clips[i].length = halves->left.length;
        if (alone) {
            *stored = std::move(halves->left);
        } else {
            halves->right = copy_of(std::move(halves->right));
            auto left = copy_of(std::move(halves->left));
            content.clips[i].source = left.id = source_();
            content.sources.push_back(std::move(left));
        }
        tail.source = halves->right.id = source_();
        content.sources.push_back(std::move(halves->right));
        content.clips.insert(content.clips.begin() + static_cast<std::ptrdiff_t>(++i), std::move(tail));
    }
    for (std::size_t i = 0; i < content.regions.size(); ++i)
        if (auto tail = cut_region(project_, content.regions[i], at)) {
            tail->id = {hidden_()};
            content.regions.insert(content.regions.begin() + static_cast<std::ptrdiff_t>(++i), std::move(*tail));
        }
}

// Makes `at` an edge. An edge that exists has divided its content before.
void PartEditor::divide(TrackId id, Tick at, bool cut_outside) {
    if (at.value <= 0 || at.value >= max_tick) return;
    const auto edge = [&](const Part& part) { return part.track == id && (part.start == at || part.end() == at); };
    if (std::ranges::any_of(project_.parts, edge)) return;
    const auto crossed = std::ranges::find_if(project_.parts, [&](const Part& part) { return part.track == id && inside(part, at); });
    if (crossed == project_.parts.end() && !cut_outside) return;
    if (id != pattern_row) cut_track(track(id), at); // A pattern sounds whole in the part where it starts.
    if (crossed == project_.parts.end()) return;
    Part later{{entity_()}, id, at, {crossed->end().value - at.value}, crossed->active, {}};
    for (auto& [variant, content] : crossed->versions) {
        cut_content(content, at);
        PartContent moved;
        const auto after = [&](Tick start) { return start >= at; };
        move_inside(content.clips, moved.clips, after);
        move_inside(content.regions, moved.regions, after);
        move_points(content.automation, moved.automation, after);
        move_inside(content.placements, moved.placements, after);
        const auto plays = [](const PartContent& half, SourceId source) {
            return std::ranges::find(half.clips, source, &MidiClip::source) != half.clips.end(); };
        // Clips on both sides can share a source. Each half then has it, and both name one source when they play.
        for (const auto& source : content.sources)
            if (plays(moved, source.id)) moved.sources.push_back(source);
        std::erase_if(content.sources, [&](const MidiSource& source) { return !plays(content, source.id); });
        later.versions.push_back({variant, std::move(moved)});
    }
    crossed->length = {at.value - crossed->start.value};
    project_.parts.push_back(std::move(later));
    order();
}

void PartEditor::order() {
    std::ranges::sort(project_.parts, [](const Part& a, const Part& b) { return std::tie(a.track, a.start) < std::tie(b.track, b.start); });
}

PartContent PartEditor::take_out(const Part& part) {
    PartContent content;
    const auto wanted = [&](Tick at) { return inside(part, at); };
    if (part.track == pattern_row) {
        move_inside(project_.pattern_placements, content.placements, wanted);
        for (const auto& placement : content.placements) taken_.erase(placement.id.value);
        return content;
    }
    auto& from = track(part.track);
    move_inside(from.clips, content.clips, wanted);
    move_inside(from.regions, content.regions, wanted);
    move_points(from.automation, content.automation, wanted);
    move_points(from.asleep, content.automation, wanted);
    for (const auto& clip : content.clips) {
        taken_.erase(clip.id.value);
        const auto source = std::ranges::find(project_.sources, clip.source, &MidiSource::id);
        if (source == project_.sources.end() || source_uses(project_, clip.source)) continue;
        for (const auto& note : source->notes) taken_.erase(note.id.value);
        content.sources.push_back(std::move(*source));
        project_.sources.erase(source);
    }
    for (const auto& region : content.regions) taken_.erase(region.id.value);
    std::ranges::sort(content.sources, {}, &MidiSource::id);
    return content;
}

// Two halves of a version can both hold a source that they share. In any other place, one with the same ID and the same
// notes is that of another version, and an edit of one must not reach the other.
bool PartEditor::played_by(TrackId id, VariantId variant, SourceId source) {
    const auto& clips = track(id).clips;
    return std::ranges::any_of(project_.parts, [&](const Part& part) {
        return part.track == id && part.active == variant && std::ranges::any_of(clips, [&](const MidiClip& clip) {
            return clip.source == source && inside(part, clip.start); }); });
}

void PartEditor::put_in(const Part& part, VariantId variant, PartContent content) {
    // An edit can have moved an object out of this part while another version played. The project keeps that one.
    const auto claim = [&](auto& id) {
        if (!taken_.insert(id.value).second) taken_.insert((id = {hidden_()}).value);
    };
    for (auto& placement : content.placements) {
        claim(placement.id);
        project_.pattern_placements.push_back(placement);
    }
    if (part.track == pattern_row) return;
    std::map<SourceId, SourceId> renamed;
    for (auto& source : content.sources) {
        const auto old = source.id;
        const auto* present = find_source(project_, old);
        if (present && *present == source && (!source_uses(project_, old) || played_by(part.track, variant, old))) continue;
        if (present) renamed.emplace(old, source.id = source_());
        for (auto& note : source.notes) claim(note.id);
        project_.sources.insert(std::ranges::lower_bound(project_.sources, source.id, {}, &MidiSource::id), std::move(source));
    }
    auto& to = track(part.track);
    for (auto& clip : content.clips) {
        claim(clip.id);
        if (const auto found = renamed.find(clip.source); found != renamed.end()) clip.source = found->second;
        to.clips.push_back(std::move(clip));
    }
    for (auto& region : content.regions) {
        claim(region.id);
        to.regions.push_back(std::move(region));
    }
    for (auto& stored : content.automation) {
        auto& lanes = stored.instrument.empty() ? to.automation : to.asleep;
        const auto lane = std::ranges::find_if(lanes, [&](const Automation& item) {
            return item.slot == stored.slot && item.parameter == stored.parameter && item.instrument == stored.instrument; });
        if (lane == lanes.end()) {
            lanes.push_back(std::move(stored));
            continue;
        }
        const auto position = std::ranges::lower_bound(lane->points, stored.points.front().at, {}, &AutomationPoint::at);
        lane->points.insert(position, stored.points.begin(), stored.points.end());
    }
}

void PartEditor::try_variant(const std::vector<TrackId>& tracks, Tick start, Tick end, VariantId variant) {
    for (const auto id : tracks) {
        divide(id, start, true);
        divide(id, end, true);
        std::map<PatternId, PatternId> patterns;
        std::vector<Part> added;
        auto next = start;
        const auto fill = [&](Tick to) {
            if (next < to) added.push_back({{entity_()}, id, next, {to.value - next.value}, {}, {}});
        };
        for (const auto& part : project_.parts) {
            if (part.track != id || part.start < start || part.start >= end) continue;
            fill(part.start);
            next = part.end();
        }
        fill(end);
        project_.parts.insert(project_.parts.end(), added.begin(), added.end());
        order();
        for (auto& part : project_.parts) {
            if (part.track != id || part.start < start || part.start >= end) continue;
            auto stored = take_out(part);
            put_in(part, part.active, stored);
            // What is also placed elsewhere stays linked to the version that was there. The new one gets its own copy.
            std::map<SourceId, SourceId> copies;
            if (id == pattern_row) {
                for (auto& placement : project_.pattern_placements) {
                    if (!inside(part, placement.start)) continue;
                    const auto [copy, fresh] = patterns.try_emplace(placement.pattern);
                    if (fresh) copy->second = copy_pattern_(placement.pattern);
                    placement.pattern = copy->second;
                }
            } else for (auto& clip : track(id).clips) {
                if (!inside(part, clip.start) || std::ranges::binary_search(stored.sources, clip.source, {}, &MidiSource::id)) continue;
                const auto [copy, fresh] = copies.try_emplace(clip.source);
                if (fresh) {
                    auto source = copy_of(*find_source(project_, clip.source));
                    for (const auto& note : source.notes) taken_.insert(note.id.value);
                    copy->second = add_source_(std::move(source));
                }
                clip.source = copy->second;
            }
            part.versions.insert(std::ranges::lower_bound(part.versions, part.active, {}, &PartVersion::variant),
                                 {part.active, std::move(stored)});
            part.active = variant;
        }
    }
}

bool PartEditor::select_variant(const std::vector<TrackId>& tracks, Tick start, Tick end, VariantId variant) {
    bool found = false;
    for (const auto id : tracks) {
        // A part that is chosen in one piece keeps its edges.
        const auto offered = [&](Tick at) {
            const auto part = std::ranges::find_if(project_.parts, [&](const Part& item) { return item.track == id && inside(item, at); });
            return part != project_.parts.end() && std::ranges::find(part->versions, variant, &PartVersion::variant) != part->versions.end();
        };
        if (offered(start)) divide(id, start, false);
        if (offered(end)) divide(id, end, false);
        for (auto& part : project_.parts) {
            if (part.track != id || part.end() <= start || part.start >= end) continue;
            found |= part.active == variant;
            const auto chosen = std::ranges::find(part.versions, variant, &PartVersion::variant);
            if (chosen == part.versions.end()) continue;
            found = true;
            // The chosen version still counts as a use of its sources here, so none that it needs leaves the project.
            auto stored = take_out(part);
            auto content = std::move(chosen->content);
            part.versions.erase(chosen);
            put_in(part, variant, std::move(content));
            part.versions.insert(std::ranges::lower_bound(part.versions, part.active, {}, &PartVersion::variant),
                                 {part.active, std::move(stored)});
            part.active = variant;
        }
    }
    return found;
}

void refuse_missing(const Project& project, std::uint64_t id, const char* otherwise) {
    const auto name = [&](VariantId variant) {
        const auto found = std::ranges::find(project.part_variants, variant, &PartVariant::id);
        return found == project.part_variants.end() ? std::string("Original") : "the variant \"" + found->name + "\"";
    };
    for (const auto& part : project.parts)
        for (const auto& [variant, content] : part.versions) {
            const auto has = [&](const auto& items) {
                return std::ranges::any_of(items, [&](const auto& item) { return item.id.value == id; }); };
            if (!has(content.clips) && !has(content.regions) && !has(content.placements) &&
                !std::ranges::any_of(content.sources, [&](const MidiSource& source) { return has(source.notes); })) continue;
            throw Error(ErrorCode::missing, "This belongs to " + name(variant) + ", which is not playing there. Choose it first: variants.select");
        }
    for (const auto& sound : project.sounds)
        for (const auto& [variant, content] : sound.versions) {
            const auto has = [&](const auto& items) { return std::ranges::any_of(items, [&](const auto& item) { return item.id.value == id; }); };
            if (has(content->inserts) || has(content->sends))
                throw Error(ErrorCode::missing, "This belongs to the sound of " + name(variant) +
                    ", which is not playing there. Choose it first: variants.select-sound");
        }
    throw Error(ErrorCode::missing, otherwise);
}

} // namespace kj
