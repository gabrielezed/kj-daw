#pragma once

#include <kj/project.hpp>

#include <algorithm>
#include <optional>
#include <vector>

// VARIANT-002 (ADR-118): which variants a place of the arrangement offers. A place is a range on some tracks. Without tracks
// it is a section: every track and the pattern row, as in the commands (ADR-135).
namespace kj::ui {

struct VariantPlace {
    std::vector<TrackId> tracks;
    Tick start{}, length{}; // Zero reaches the end of the song, as in the commands.
    bool section() const { return tracks.empty(); }
    std::int64_t end() const { return length.value ? start.value + length.value : max_tick; }
    bool covers(TrackId track) const { return section() || std::ranges::find(tracks, track) != tracks.end(); }
    bool covers(const Part& part) const {
        return covers(part.track) && part.start.value < end() && part.end() > start;
    }
    bool operator==(const VariantPlace&) const = default;
};

struct VariantChoice {
    std::vector<VariantId> offered;        // In order of creation, from Original. Without those put away, unless they play.
    std::vector<VariantId> away;
    std::optional<VariantId> active;       // None when the pieces play different ones.
    bool several() const { return offered.size() > 1; }
    std::size_t index() const {
        return active ? static_cast<std::size_t>(std::ranges::find(offered, *active) - offered.begin()) : offered.size();
    }
};

inline VariantPlace whole_track(TrackId track) { return {{track}, {}, {}}; }
inline VariantPlace place_of(const Part& part) { return {{part.track}, part.start, part.length}; }
inline VariantPlace place_of(const Marker& section) { return {{}, section.start, section.length}; }

inline bool part_has(const Part& part, VariantId variant) {
    return part.active == variant || std::ranges::find(part.versions, variant, &PartVersion::variant) != part.versions.end();
}

// The variants of a section are those that several tracks have, or a track and the pattern row. The others belong to one track.
inline VariantChoice section_choice(const Project& project, const VariantPlace& place) {
    std::vector<const Part*> parts;
    for (const auto& part : project.parts)
        if (place.covers(part)) parts.push_back(&part);
    VariantChoice result;
    if (parts.empty()) return result;
    result.offered.push_back({});
    if (std::ranges::all_of(parts, [](const Part* part) { return !part->active.value; })) result.active = VariantId{};
    for (const auto& variant : project.part_variants) {
        const auto has = [&](const Part* part) { return part_has(*part, variant.id); };
        const auto first = std::ranges::find_if(parts, has);
        if (first == parts.end() || std::none_of(first, parts.end(), [&](const Part* part) { return part->track != (*first)->track && has(part); })) continue;
        const bool plays = std::ranges::any_of(parts, [&](const Part* part) { return part->active == variant.id; });
        (variant.away && !plays ? result.away : result.offered).push_back(variant.id);
        // A track that does not have it, such as one that came later, plays its Original.
        if (plays && std::ranges::all_of(parts, [&](const Part* part) { return part->active == (has(part) ? variant.id : VariantId{}); }))
            result.active = variant.id;
    }
    return result;
}

// Every variant that a part of the place has or, with `everywhere`, only those that all of its parts have.
inline VariantChoice choice_at(const Project& project, const VariantPlace& place, bool everywhere = false) {
    if (place.section()) return section_choice(project, place);
    std::vector<const Part*> parts;
    for (const auto& part : project.parts)
        if (place.covers(part)) parts.push_back(&part);
    VariantChoice result;
    if (parts.empty()) return result;
    if (std::ranges::all_of(parts, [&](const Part* part) { return part->active == parts.front()->active; })) result.active = parts.front()->active;
    const auto offer = [&](VariantId id, bool away) {
        const auto has = [&](const Part* part) { return part_has(*part, id); };
        if (!(everywhere ? std::ranges::all_of(parts, has) : std::ranges::any_of(parts, has))) return;
        const bool plays = std::ranges::any_of(parts, [&](const Part* part) { return part->active == id; });
        (away && !plays ? result.away : result.offered).push_back(id);
    };
    offer({}, false);
    for (const auto& variant : project.part_variants) offer(variant.id, variant.away);
    return result;
}

// The variants of a track as a whole. None unless its parts reach from the start to the end of the song.
inline VariantChoice track_choice(const Project& project, TrackId track) {
    std::int64_t reached = 0;
    for (const auto& part : project.parts) // Ordered by track and start.
        if (part.track == track && part.start.value == reached) reached = part.end().value;
    return reached == max_tick ? choice_at(project, whole_track(track), true) : VariantChoice{};
}

// Nothing plays there in any version, so there is nothing to choose.
inline bool silent(const Project& project, const Part& part) {
    if (std::ranges::any_of(part.versions, [](const PartVersion& version) { return version.content != PartContent{}; })) return false;
    const auto none = [&](const auto& items) {
        return std::ranges::none_of(items, [&](const auto& item) { return item.start >= part.start && item.start < part.end(); });
    };
    if (part.track == pattern_row) return none(project.pattern_placements);
    const auto track = std::ranges::find(project.tracks, part.track, &Track::id);
    return track == project.tracks.end() || (none(track->clips) && none(track->regions));
}

// A part with variants of its own, which neither the header of the track nor a section above it shows. In a section that plays
// a mix, every part with something in it says what it plays.
inline bool stands_alone(const Project& project, const Part& part) {
    const auto whole = track_choice(project, part.track);
    const auto own = choice_at(project, place_of(part));
    const auto beyond = [&](const VariantChoice& shown) {
        return std::ranges::any_of(own.offered, [&](VariantId id) { return std::ranges::find(shown.offered, id) == shown.offered.end(); });
    };
    return own.several() && beyond(whole) && std::ranges::none_of(project.markers, [&](const Marker& marker) {
        if (!marker.length.value || marker.start > part.start || marker.start.value + marker.length.value < part.end().value) return false;
        const auto section = section_choice(project, place_of(marker));
        return !beyond(section) && (section.active || silent(project, part));
    });
}

inline std::string variant_name(const Project& project, VariantId id) {
    const auto found = std::ranges::find(project.part_variants, id, &PartVariant::id);
    return found == project.part_variants.end() ? "Original" : found->name;
}

} // namespace kj::ui
