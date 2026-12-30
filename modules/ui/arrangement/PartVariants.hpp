#pragma once

#include <kj/project.hpp>

#include <algorithm>
#include <optional>
#include <vector>

// VARIANT-002 (ADR-118): which variants a place of the arrangement offers. A place is a range on some tracks.
namespace kj::ui {

struct VariantPlace {
    std::vector<TrackId> tracks;
    Tick start{}, length{}; // Zero reaches the end of the song, as in the commands.
    std::int64_t end() const { return length.value ? start.value + length.value : max_tick; }
    bool covers(const Part& part) const {
        return std::ranges::find(tracks, part.track) != tracks.end() && part.start.value < end() && part.end() > start;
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

inline bool part_has(const Part& part, VariantId variant) {
    return part.active == variant || std::ranges::find(part.versions, variant, &PartVersion::variant) != part.versions.end();
}

// Every variant that a part of the place has or, with `everywhere`, only those that all of its parts have.
inline VariantChoice choice_at(const Project& project, const VariantPlace& place, bool everywhere = false) {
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

// A part with variants of its own, which the header of the track does not show.
inline bool stands_alone(const Project& project, const Part& part) {
    const auto whole = track_choice(project, part.track);
    const auto own = choice_at(project, place_of(part));
    return own.several() && std::ranges::any_of(own.offered, [&](VariantId id) { return std::ranges::find(whole.offered, id) == whole.offered.end(); });
}

inline std::string variant_name(const Project& project, VariantId id) {
    const auto found = std::ranges::find(project.part_variants, id, &PartVariant::id);
    return found == project.part_variants.end() ? "Original" : found->name;
}

} // namespace kj::ui
