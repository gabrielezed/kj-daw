#include <kj/midi_edit.hpp>

#include <algorithm>
#include <map>
#include <cmath>

namespace kj {

MidiEdit midi_edit(const Project& project, MidiDestination target, const MidiPerformance& take) {
    MidiEdit result;
    auto& batch = result.commands;
    const auto track = std::ranges::find(project.tracks, target.track, &Track::id);
    if (track == project.tracks.end()) throw Error(ErrorCode::missing, "Choose a track for the MIDI take");
    const MidiSource* prior{};
    SourceId id{project.next_source_id};
    std::int64_t offset{};
    auto room = max_bulk_notes;
    std::size_t available = max_control_points;
    for (const auto& source : project.sources)
        for (const auto& lane : source.controls) available -= lane.points.size();
    if (target.pattern.value) {
        const auto* pattern = find_pattern(project, target.pattern);
        if (!pattern || pattern->length != take.length) throw Error(ErrorCode::invalid, "Pattern changed during recording");
        const auto lane = std::ranges::find(pattern->lanes, target.track, &PatternLane::track);
        if (lane == pattern->lanes.end()) {
            batch.emplace_back(AddPatternLane{target.pattern, target.track, "MIDI take"});
            room -= 2;
        } else {
            id = lane->source;
            prior = find_source(project, id);
        }
    } else {
        const MidiClip* clip{};
        if (!target.fresh) for (const auto& item : track->clips)
            if (item.start <= target.start && target.start.value <= item.start.value + item.length.value &&
                (!clip || clip->start < item.start)) clip = &item;
        if (!clip) {
            batch.emplace_back(AddClip{target.track, "MIDI take", target.start, take.length});
            room -= 2;
        } else {
            offset = target.start.value - clip->start.value;
            prior = find_source(project, clip->source);
            if (source_uses(project, clip->source) > 1) {
                batch.emplace_back(MakeUnique{clip->id});
                const auto cost = prior->notes.size() + 1;
                if (room <= cost) throw Error(ErrorCode::limit, "Linked clip too large to copy. Recover as a new clip");
                room -= cost;
                for (const auto& lane : prior->controls) {
                    if (lane.points.size() > available) throw Error(ErrorCode::limit, "Linked controls too large to copy");
                    available -= lane.points.size();
                }
            } else id = clip->source;
            if (offset + take.length.value > clip->length.value)
                batch.emplace_back(ResizeClip{clip->id, {offset + take.length.value}});
        }
    }
    const auto end = offset + (take.covered.value ? take.covered.value : take.length.value);
    const auto length = std::max(prior ? prior->length.value : 0, offset + take.length.value);
    const bool replace = prior && target.replace;
    std::vector<NoteData> notes;
    if (replace) for (const auto& item : prior->notes) {
        auto key = item.data;
        const auto release = key.start.value + key.duration.value;
        if (release <= offset || key.start.value >= end) notes.push_back(key);
        else {
            if (key.start.value < offset) {
                key.duration.value = offset - key.start.value;
                notes.push_back(key);
            }
            if (release > end) {
                key.start = {end};
                key.duration = {release - end};
                notes.push_back(key);
            }
        }
    }
    if (notes.size() > room || (notes.size() == room && !take.notes.empty()))
        throw Error(ErrorCode::limit, "Too many notes to replace safely. Recover as a new clip");
    for (auto key : take.notes) {
        if (notes.size() >= room) { ++result.skipped_notes; continue; }
        key.start.value += offset;
        notes.push_back(key);
    }
    if (replace) batch.emplace_back(ReplaceSourceNotes{id, std::move(notes)});
    else if (!notes.empty()) batch.emplace_back(AddSourceNotes{id, std::move(notes)});

    using Points = std::map<std::int64_t, AutomationPoint>;
    std::map<unsigned, Points> lanes;
    for (const auto& lane : take.controls) lanes[lane.control];
    if (prior) for (const auto& lane : prior->controls) {
        if (!replace && !lanes.contains(lane.control)) continue;
        auto& points = lanes[lane.control];
        for (const auto& point : lane.points) {
            if (replace && point.at.value >= offset && point.at.value < end) ++available;
            else points[point.at.value] = point;
        }
    }
    // Anchor the old lane immediately outside the punch. Clearing a
    // section must not join distant points across the recorded silence.
    if (prior) for (const auto& lane : prior->controls) {
        if (!lanes.contains(lane.control)) continue;
        auto& points = lanes[lane.control];
        const Automation old{{}, {}, lane.points};
        const auto anchor = [&](std::int64_t tick) {
            if (tick < 0 || tick >= prior->length.value || points.contains(tick)) return;
            if (!available) { ++result.skipped_points; return; }
            --available;
            points.emplace(tick, AutomationPoint{{tick}, static_cast<int>(std::lround(automation_value(old, {tick})))});
        };
        anchor(offset - 1);
        anchor(end);
        if (replace && (offset || end < prior->length.value)) {
            if (const auto rest = control_rest(lane.control)) {
                if (available) { points[offset] = {{offset}, *rest}; --available; }
                if (available && end > offset + 1) { points[end - 1] = {{end - 1}, *rest}; --available; }
            }
        }
    }
    for (const auto& lane : take.controls) {
        auto& points = lanes[lane.control];
        for (auto point : lane.points) {
            point.at.value += offset;
            if (!points.contains(point.at.value)) {
                if (!available) { ++result.skipped_points; continue; }
                --available;
            }
            points[point.at.value] = point;
        }
    }
    for (const auto& [number, points] : lanes) {
        if (points.empty() && (!prior || std::ranges::find(prior->controls, number, &ControlLane::control) == prior->controls.end())) continue;
        SetSourceControl set{id, number, {}};
        for (const auto& item : points) set.points.push_back(item.second);
        if (set.points.size() <= max_automation_points) batch.emplace_back(std::move(set));
        else {
            // The public decoder admits 65,536 points per command.
            Tick from{};
            for (std::size_t first = 0; first < set.points.size(); first += max_automation_points) {
                const auto next = std::min(first + max_automation_points, set.points.size());
                const auto until = next == set.points.size() ? Tick{length} : set.points[next].at;
                const auto part = std::span(set.points).subspan(first, next - first);
                batch.emplace_back(ReplaceSourceControlRange{id, number, from, until, {part.begin(), part.end()}});
                from = until;
            }
        }
    }
    return result;
}

} // namespace kj
