#include "Arrangement.hpp"
#include "../components/AskText.hpp"

// VARIANT-002 (ADR-118): the switch on tracks and parts. Every gesture is one of the variants.* operations.
namespace kj::ui {
namespace {

constexpr int text_right = 118; // Where the buttons of a track header begin.

int width_of(const juce::String& value) { return juce::GlyphArrangement::getStringWidthInt(font(11, true), value); }

juce::String name_of(const Project& project, VariantId id) { return juce::String::fromUTF8(variant_name(project, id).c_str()); }

// Consecutive switches of one place are one undo step.
HistoryStep step_of(const VariantPlace& place) {
    std::uint64_t mark = 1469598103934665603ULL;
    const auto mix = [&](std::uint64_t value) { mark = (mark ^ value) * 1099511628211ULL; };
    for (const auto track : place.tracks) mix(track.value);
    mix(static_cast<std::uint64_t>(place.start.value));
    mix(static_cast<std::uint64_t>(place.length.value));
    return {mark | (1ULL << 63), "Change Variant"};
}

} // namespace

juce::String Arrangement::variant_label(const VariantChoice& choice, int room, bool original) const {
    const auto name = original ? juce::String("Original") : choice.active ? name_of(*state.view.project, *choice.active) : juce::String("Mix");
    if (original || !choice.active) return name;
    const auto number = juce::String(static_cast<int>(choice.index()) + 1) + "/" + juce::String(static_cast<int>(choice.offered.size()));
    const auto full = name + "  " + number;
    return width_of(full) <= room ? full : width_of(name) <= room ? name : number;
}

std::optional<juce::Rectangle<int>> Arrangement::track_switch(int index) const {
    const auto& tracks = state.view.project->tracks;
    if (index < 0 || index >= static_cast<int>(tracks.size()) || track_height(index) < 40) return {};
    const auto height = track_height(index);
    const auto& track = tracks[static_cast<std::size_t>(index)];
    if (!track_choice(*state.view.project, track.id).several()) return {};
    const auto left = 35 + 8 * depth(track.id);
    if (text_right - left < 2 * VariantSwitch::arrow + 20) return {};
    return juce::Rectangle<int>(left, row(index) + (height >= 66 ? 49 : 27), text_right - left, VariantSwitch::height);
}

std::optional<juce::Rectangle<int>> Arrangement::track_plus(int index) const {
    const auto& tracks = state.view.project->tracks;
    if (index < 0 || index >= static_cast<int>(tracks.size()) || track_height(index) < 40 || track_switch(index)) return {};
    const auto& track = tracks[static_cast<std::size_t>(index)];
    if (track.clips.empty() && track.regions.empty()) return {}; // Nothing to try an alternative of.
    return juce::Rectangle<int>(text_right - 16, row(index) + 26, 16, VariantSwitch::height);
}

std::optional<juce::Rectangle<int>> Arrangement::part_switch(const Part& part, int index) const {
    const auto height = track_height(index);
    if (automation || height < 40) return {}; // The points of a lane drawn over the items come first.
    const auto left = static_cast<int>(std::max(0.0f, timeline.x(part.start.value))) + header_width + 4;
    const auto right = std::min(static_cast<float>(getWidth()), static_cast<float>(header_width) + timeline.x(part.end().value)) - 4.0f;
    const auto room = static_cast<int>(right) - left;
    if (room < VariantSwitch::width) return {};
    return juce::Rectangle<int>(left, row(index) + height - 20, std::min(room, switch_width(place_of(part))), VariantSwitch::height);
}

int Arrangement::switch_width(const VariantPlace& place) const {
    int widest = width_of("Original");
    for (const auto id : choice_at(*state.view.project, place).offered) widest = std::max(widest, width_of(name_of(*state.view.project, id)));
    return std::min(widest + 2 * VariantSwitch::arrow + 34, 190);
}

// At the right end, because the pattern blocks have their names on the left.
std::optional<juce::Rectangle<int>> Arrangement::row_switch(const Part& part) const {
    if (!pattern_lane()) return {};
    const auto left = static_cast<int>(std::max(0.0f, timeline.x(part.start.value))) + header_width + 4;
    const auto right = static_cast<int>(std::min(static_cast<float>(getWidth()), static_cast<float>(header_width) + timeline.x(part.end().value))) - 4;
    if (right - left < VariantSwitch::width) return {};
    const auto width = std::min(right - left, switch_width(place_of(part)));
    return juce::Rectangle<int>(right - width, marker_bottom() + pattern_height - 20, width, VariantSwitch::height);
}

// Where the switch of a section ends. The last pixels of the section are its handle.
static constexpr int section_handle = 9;

std::optional<juce::Rectangle<int>> Arrangement::section_switch(const Marker& marker) const {
    if (!marker_lane() || !marker.length.value || (marker_drag && marker_drag->id == marker.id && marker_drag->start != marker_drag->from)) return {};
    const auto left = static_cast<int>(std::max(0.0f, timeline.x(marker.start.value))) + header_width + 4;
    const auto right = static_cast<int>(std::min(static_cast<float>(getWidth() - header_width), timeline.x(marker.start.value + marker.length.value))) + header_width - section_handle;
    const auto place = place_of(marker);
    if (right - left < VariantSwitch::width || !section_choice(*state.view.project, place).several()) return {};
    const auto name = width_of(juce::String::fromUTF8(marker.name.c_str())) + 14;
    const auto width = std::clamp(right - left - name, static_cast<int>(VariantSwitch::width), switch_width(place));
    return juce::Rectangle<int>(right - width, conductor_bottom() + 4, width, VariantSwitch::height);
}

std::optional<juce::Rectangle<int>> Arrangement::section_plus(const Marker& marker) const {
    if (!marker_lane() || !marker.length.value || marker_drag) return {};
    const auto left = static_cast<int>(std::max(0.0f, timeline.x(marker.start.value))) + header_width + 4;
    const auto right = static_cast<int>(std::min(static_cast<float>(getWidth() - header_width), timeline.x(marker.start.value + marker.length.value))) + header_width - section_handle;
    const auto& project = *state.view.project;
    const auto place = place_of(marker);
    if (right - left < 40 || section_choice(project, place).several()) return {};
    const auto plays = [&](const auto& items) {
        return std::ranges::any_of(items, [&](const auto& item) { return item.start >= place.start && item.start.value < place.end(); });
    };
    if (!plays(project.pattern_placements) &&
        std::ranges::none_of(project.tracks, [&](const Track& track) { return plays(track.clips) || plays(track.regions); })) return {}; // Nothing to try an alternative of.
    return juce::Rectangle<int>(right - 16, conductor_bottom() + 4, 16, VariantSwitch::height);
}

std::optional<Arrangement::SwitchHit> Arrangement::variant_switch_at(juce::Point<int> at) const {
    if (at.y < lane_top()) {
        if (at.x < header_width || at.y < conductor_bottom()) return {};
        if (at.y >= marker_bottom()) {
            for (const auto& part : state.view.project->parts)
                if (part.track == pattern_row && stands_alone(*state.view.project, part))
                    if (const auto area = row_switch(part); area && area->contains(at)) return SwitchHit{place_of(part), VariantSwitch::part_at(*area, at), false};
            return {};
        }
        const auto* marker = hit_marker(at.x);
        if (!marker) return {};
        if (const auto area = section_switch(*marker); area && area->contains(at)) return SwitchHit{place_of(*marker), VariantSwitch::part_at(*area, at), false};
        if (const auto area = section_plus(*marker); area && area->expanded(2).contains(at)) return SwitchHit{place_of(*marker), VariantSwitch::Part::name, true};
        return {};
    }
    const auto index = lane_at(at.y);
    const auto& tracks = state.view.project->tracks;
    if ( index < 0 || index >= static_cast<int>(tracks.size())) return {};
    const auto track = tracks[static_cast<std::size_t>(index)].id;
    if (at.x < header_width) {
        if (const auto area = track_switch(index); area && area->contains(at)) return SwitchHit{whole_track(track), VariantSwitch::part_at(*area, at), false};
        if (const auto area = track_plus(index); area && area->expanded(2).contains(at)) return SwitchHit{whole_track(track), VariantSwitch::Part::name, true};
        return {};
    }
    for (const auto& part : state.view.project->parts)
        if (part.track == track && stands_alone(*state.view.project, part))
            if (const auto area = part_switch(part, index); area && area->contains(at)) return SwitchHit{place_of(part), VariantSwitch::part_at(*area, at), false};
    return {};
}

void Arrangement::paint_track_switch(juce::Graphics& g, const Palette& p, int index) const {
    const auto track = state.view.project->tracks[static_cast<std::size_t>(index)].id;
    const auto place = whole_track(track);
    const bool over = variant_hover && variant_hover->place == place;
    if (const auto area = track_switch(index)) {
        const bool original = hearing_original && hearing_original->covers(track);
        VariantSwitch::paint(g, p, *area, variant_label(track_choice(*state.view.project, track), area->getWidth() - 2 * VariantSwitch::arrow, original),
                             original ? VariantSwitch::Part::name : over ? variant_hover->part : VariantSwitch::Part::none, 1.0f);
    } else if (const auto plus = track_plus(index)) VariantSwitch::paint_plus(g, p, *plus, over && variant_hover->plus);
}

void Arrangement::paint_parts(juce::Graphics& g, const Palette& p) const {
    const auto& project = *state.view.project;
    const auto width = static_cast<float>(getWidth() - header_width);
    for (const auto& part : project.parts) {
        const auto index = index_of(part.track);
        if (!index || track_height(*index) <= compact_height) continue;
        const auto left = timeline.x(part.start.value), right = timeline.x(part.end().value);
        const auto bottom = static_cast<float>(row(*index) + track_height(*index)) - 2.0f;
        if (right < 0 || left > width || bottom < static_cast<float>(lane_top()) || bottom - 20 > static_cast<float>(getHeight())) continue;
        if (!stands_alone(project, part)) continue;
        paint_part(g, p, part, bottom, part_switch(part, *index));
    }
}

void Arrangement::paint_part(juce::Graphics& g, const Palette& p, const Part& part, float bottom, std::optional<juce::Rectangle<int>> area) const {
    const auto& project = *state.view.project;
    const auto left = timeline.x(part.start.value), right = std::min(static_cast<float>(getWidth() - header_width), timeline.x(part.end().value));
    const auto place = place_of(part);
    const bool original = hearing_original && hearing_original->place.covers(part);
    const auto variant = std::ranges::find(project.part_variants, original ? VariantId{} : part.active, &PartVariant::id);
    const bool chosen = chosen_place && chosen_place->covers(part);
    const auto colour = variant == project.part_variants.end() ? p.muted : variant->colour ? juce::Colour(0xff000000u | variant->colour) : p.accent;
    g.setColour(colour.withAlpha(chosen ? 1.0f : 0.75f));
    g.fillRect(juce::Rectangle<float>(left, bottom - (chosen ? 3.0f : 2.0f), right - left, chosen ? 3.0f : 2.0f));
    g.fillRect(juce::Rectangle<float>(left, bottom - 8.0f, 2.0f, 8.0f));
    g.fillRect(juce::Rectangle<float>(right - 2.0f, bottom - 8.0f, 2.0f, 8.0f));
    if (!area) return;
    VariantSwitch::paint(g, p, area->translated(-header_width, 0),
                         variant_label(choice_at(project, place), area->getWidth() - 2 * VariantSwitch::arrow, original),
                         original ? VariantSwitch::Part::name : variant_hover && variant_hover->place == place ? variant_hover->part
                                                                                                               : VariantSwitch::Part::none, 1.0f);
}

// The time selection comes first, then the selected items, then the track.
std::optional<VariantPlace> Arrangement::selected_place() const {
    const auto& project = *state.view.project;
    const auto& selection = state.selection;
    if (selection.pattern_placement.value) {
        const auto placed = std::ranges::find(project.pattern_placements, selection.pattern_placement, &PatternPlacement::id);
        if (placed == project.pattern_placements.end()) return {};
        if (time_selection) return VariantPlace{{pattern_row}, time_selection->first, {time_selection->second.value - time_selection->first.value}};
        return VariantPlace{{pattern_row}, placed->start, find_pattern(project, placed->pattern)->length};
    }
    VariantPlace place;
    auto first = max_tick, last = std::int64_t{};
    for (const auto& track : project.tracks) {
        bool held = false;
        const auto add = [&](std::int64_t start, std::int64_t end) {
            held = true;
            first = std::min(first, start);
            last = std::max(last, end);
        };
        for (const auto& clip : track.clips)
            if (selection.clips.contains(clip.id)) add(clip.start.value, clip.start.value + clip.length.value);
        for (const auto& region : track.regions)
            if (const auto* asset = find_asset(project, region.asset); asset && selection.regions.contains(region.id))
                add(region.start.value, region_end_tick(region.start, played_frames(region), asset->metadata.rate).value);
        if (held) place.tracks.push_back(track.id);
    }
    const bool items = !place.tracks.empty();
    if (!items) {
        if (std::ranges::find(project.tracks, selection.track, &Track::id) == project.tracks.end()) return {};
        place.tracks.push_back(selection.track);
    }
    if (time_selection) {
        first = time_selection->first.value;
        last = time_selection->second.value;
    } else if (!items) return place;
    last = std::min(last, max_tick);
    place.start = {first};
    place.length = {last - first};
    if (last <= first) return {};
    return place;
}

// What T and O work on: the place that was chosen last, or the parts under the selection.
std::optional<VariantPlace> Arrangement::version_place() const {
    const auto& project = *state.view.project;
    if (chosen_place && choice_at(project, *chosen_place).several()) return chosen_place;
    const auto selected = selected_place();
    if (!selected) return {};
    const bool track_only = !selected->start.value && !selected->length.value;
    if (track_only) {
        if (track_choice(project, selected->tracks.front()).several()) return selected;
        const Part* found{};
        for (const auto& part : project.parts)
            if (part.track == selected->tracks.front() && choice_at(project, place_of(part)).several() &&
                (!found || (part.start <= playhead && playhead < part.end()))) found = &part;
        return found ? std::optional(place_of(*found)) : std::nullopt;
    }
    if (!choice_at(project, *selected).several()) return {};
    if (time_selection) return selected;
    // Selected items stand for the parts in which they start, so that the parts change in one piece.
    std::optional<VariantPlace> result;
    for (const auto& part : project.parts) {
        if (!selected->covers(part) || !choice_at(project, place_of(part)).several()) continue;
        const auto track = std::ranges::find(project.tracks, part.track, &Track::id);
        const auto starts = [&](const auto& items, const auto& chosen) {
            return std::ranges::any_of(items, [&](const auto& item) { return chosen.contains(item.id) && item.start >= part.start && item.start < part.end(); });
        };
        if (!starts(track->clips, state.selection.clips) && !starts(track->regions, state.selection.regions)) continue;
        if (!result) { result = place_of(part); continue; }
        const auto start = std::min(result->start.value, part.start.value), end = std::max(result->end(), part.end().value);
        result->start = {start};
        result->length = {end - start};
        if (std::ranges::find(result->tracks, part.track) == result->tracks.end()) result->tracks.push_back(part.track);
    }
    return result;
}

void Arrangement::try_variant() {
    // A section that was clicked, as long as its range is the selected one.
    const bool section = chosen_place && chosen_place->section() && time_selection && time_selection->first == chosen_place->start &&
                         time_selection->second.value == chosen_place->end();
    const auto place = section ? chosen_place : selected_place();
    if (!place) {
        if (report) report("Select a track, some items, a section or a range first. V tries a variant of it.");
        return;
    }
    try_variant(*place);
}

void Arrangement::try_variant(const VariantPlace& place) {
    const auto before = state.view.project;
    const auto created = state.commit({TryVariant{place.tracks, place.start, place.length, section_variant_name(place)}});
    follow_pattern(*before);
    chosen_place = place; // The items keep their IDs in every version, so the selection stays.
    if (place_changed) place_changed();
    if (notice) notice("New variant  /  " + name_of(*state.view.project, {created.front()}) + "  /  T switches, hold O to hear Original");
    repaint();
}

void Arrangement::choose_variant(const VariantPlace& place, VariantId variant) {
    const Command command = SelectVariant{place.tracks, place.start, place.length, variant};
    const auto step = step_of(place);
    const auto before = state.view.project;
    state.commit_result(std::span(&command, 1), state.view.revision, {}, &step);
    follow_pattern(*before);
    chosen_place = place;
    if (place_changed) place_changed();
    if (notice) notice("Variant  /  " + name_of(*state.view.project, variant));
    repaint();
}

// "Drop 2" for the first alternative of the section Drop. KJ names the others.
std::string Arrangement::section_variant_name(const VariantPlace& place) const {
    const auto& project = *state.view.project;
    const auto marker = std::ranges::find_if(project.markers, [&](const Marker& item) { return item.length.value && place_of(item) == place; });
    if (marker == project.markers.end()) return {};
    for (unsigned number = 2;; ++number) {
        auto name = marker->name + " " + std::to_string(number);
        if (!valid_name(name)) return {};
        if (std::ranges::find(project.part_variants, name, &PartVariant::name) == project.part_variants.end()) return name;
    }
}

// A placement keeps its ID in every version while its pattern changes. The Channel Rack then goes on with the one that plays.
void Arrangement::follow_pattern(const Project& before) {
    auto& selection = state.selection;
    const auto* shown = find_pattern(before, selection.pattern);
    if (!shown) return;
    for (const auto& old : before.pattern_placements) {
        if (old.pattern != shown->id) continue;
        const auto& now = state.view.project->pattern_placements;
        const auto placed = std::ranges::find(now, old.id, &PatternPlacement::id);
        if (placed == now.end() || placed->pattern == old.pattern) continue;
        const auto& lanes = find_pattern(*state.view.project, placed->pattern)->lanes;
        const auto index = static_cast<std::size_t>(std::ranges::find(shown->lanes, selection.pattern_lane, &PatternLane::id) - shown->lanes.begin());
        if (selection.editing_pattern_lane && index < lanes.size()) selection.choose_lane(placed->pattern, lanes[index]);
        else {
            selection.pattern = placed->pattern;
            selection.pattern_lane = index < lanes.size() ? lanes[index].id : PatternLaneId{};
        }
        state.publish();
        return;
    }
}

void Arrangement::step_variant(const VariantPlace& place, bool backwards, bool header) {
    const auto choice = choice_at(*state.view.project, place, header);
    if (!choice.several()) return;
    const auto count = choice.offered.size();
    const auto next = !choice.active ? (backwards ? count - 1 : 0) : (choice.index() + (backwards ? count - 1 : 1)) % count;
    choose_variant(place, choice.offered[next]);
}

// T and Shift+T: the takes of the selected audio items, or the variants of the selected place.
void Arrangement::step_version(bool backwards) {
    const bool chosen = chosen_place && choice_at(*state.view.project, *chosen_place).several();
    const bool takes = std::ranges::any_of(state.selection.regions, [&](AudioRegionId id) {
        const auto* region = find_region(*state.view.project, id);
        return region && !region->takes.empty();
    });
    if (!chosen && takes) cycle_takes(state.selection.regions, backwards);
    else if (const auto place = version_place()) step_variant(*place, backwards, place->length.value == 0 && !place->start.value);
    else if (report) report("There is only one version here. V tries a variant.");
}

juce::PopupMenu Arrangement::variant_menu(const VariantPlace& place) {
    const auto project = state.view.project;
    const auto choice = choice_at(*project, place);
    juce::PopupMenu m;
    const auto act = [this, revision = state.view.revision, generation = state.generation](auto action) {
        return [guard = juce::Component::SafePointer<Arrangement>(this), revision, generation, action] {
            if (guard && guard->state.generation == generation && guard->state.view.revision == revision) guard->perform([&] { action(*guard); });
        };
    };
    for (const auto id : choice.offered)
        m.addItem(name_of(*project, id), true, choice.active == id, act([place, id](Arrangement& view) { view.choose_variant(place, id); }));
    m.addSeparator();
    if (choice.several()) {
        juce::PopupMenu beside;
        for (const auto id : choice.offered)
            if (choice.active != id) beside.addItem(name_of(*project, id), act([place, id](Arrangement& view) { view.compare_with(place, id); }));
        m.addSubMenu("Compare With", beside);
    }
    m.addItem("New Variant    V", act([place](Arrangement& view) { view.try_variant(place); }));
    if (choice.active && choice.active->value) {
        const auto id = *choice.active;
        m.addItem("Rename Variant...", act([id](Arrangement& view) { view.rename_variant(id); }));
        m.addItem("Put Away " + name_of(*project, id), act([place, id](Arrangement& view) { view.put_away(place, id); }));
    }
    if (!choice.away.empty()) m.addSubMenu("Variants Put Away", away_menu(place));
    return m;
}

void Arrangement::compare_with(const VariantPlace& place, VariantId id) {
    const auto& music = *state.view.project;
    const auto now = choice_at(music, place).active;
    if (compare) compare(SelectVariant{place.tracks, place.start, place.length, id}, now ? name_of(music, *now) : juce::String("Mix"), name_of(music, id));
}

void Arrangement::put_away(const VariantPlace& place, VariantId id) {
    const auto before = state.view.project;
    // Original takes over where the variant plays. Other places keep what they play.
    if (std::ranges::any_of(before->parts, [&](const Part& part) { return place.covers(part) && part.active == id; }))
        state.commit({SelectVariant{place.tracks, place.start, place.length, {}}, PutAwayVariant{id, true}});
    else state.commit({PutAwayVariant{id, true}});
    follow_pattern(*before);
    if (notice) notice("Put away  /  " + name_of(*state.view.project, id) + "  /  Put Away above the versions brings it back");
}

juce::PopupMenu Arrangement::away_menu(const VariantPlace& place) {
    juce::PopupMenu m;
    for (const auto id : choice_at(*state.view.project, place).away) {
        const auto act = [this, id, revision = state.view.revision, generation = state.generation](bool remove) {
            return [guard = juce::Component::SafePointer<Arrangement>(this), id, revision, generation, remove] {
                if (!guard || guard->state.generation != generation || guard->state.view.revision != revision) return;
                guard->perform([&] {
                    if (remove) guard->state.commit({RemoveVariant{id}});
                    else guard->state.commit({PutAwayVariant{id, false}});
                });
            };
        };
        juce::PopupMenu each;
        each.addItem("Bring Back", act(false));
        each.addItem("Remove", act(true));
        m.addSubMenu(name_of(*state.view.project, id), each);
    }
    return m;
}

void Arrangement::rename_variant(VariantId id) {
    const auto now = variant_name(*state.view.project, id);
    ask_text(*this, theme, "Rename Variant", {}, "Name", juce::String::fromUTF8(now.c_str()),
             [guard = juce::Component::SafePointer<Arrangement>(this), id, now, generation = state.generation](const std::string& to) {
                 if (guard && guard->state.generation == generation && !to.empty() && to != now)
                     guard->perform([&] { guard->state.commit({RenameVariant{id, to}}); });
             });
}

bool Arrangement::variant_mouse(const juce::MouseEvent& e) {
    if (e.getNumberOfClicks() < 2) tried = false;
    const auto hit = variant_switch_at(e.getPosition());
    if (!hit || e.mods.isPopupMenu()) return false;
    const bool header = e.x < header_width;
    if (!hit->place.section() && hit->place.tracks.front() != pattern_row) {
        state.selection.choose(hit->place.tracks.front(), {}, false);
        state.publish();
    }
    if (hit->plus) {
        tried = true;
        perform([&] { try_variant(hit->place); });
    } else if (tried) return true; // The second half of a double click on the plus, where an arrow is now.
    else if (hit->part == VariantSwitch::Part::name) {
        chosen_place = hit->place;
        if (open_versions) open_versions(hit->place);
    } else perform([&] { step_variant(hit->place, hit->part == VariantSwitch::Part::previous, header); });
    return true;
}

} // namespace kj::ui
