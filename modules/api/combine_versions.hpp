#pragma once

#include <kj/devices.hpp>
#include <kj/project.hpp>

#include <cstdint>
#include <string>
#include <vector>

// VARIANT-001 (ADR-137): combination compares projects in which the same version plays.
namespace kj {

// One choice of versions that an operation makes. No IDs stand for all rows or channels.
struct VersionChoice {
    bool sound{};
    std::vector<std::uint64_t> ids{};
    Tick start{}, length{};
    VariantId variant{};
    bool operator==(const VersionChoice&) const = default;
};
// Rows of one version: a track, or the pattern row, over a range.
struct VersionPlace {
    TrackId track;
    Tick start, end;
};

bool has_versions(const Project&);
bool holds(const Part&, VariantId);
bool holds(const SoundPart&, VariantId);
// What to choose so that a version plays wherever the project has it, and Original everywhere else.
std::vector<VersionChoice> choices_for(const Project&, VariantId);
Project playing_version(const Project&, VariantId, const DeviceCatalog&);
// What got another ID when its version woke, because the project had one like it: the kind, the ID that waited, the new one.
struct Renamed {
    std::string kind;
    std::uint64_t waited{}, now{};
};
std::vector<Renamed> renamed(const Project& before, const Project& playing);
// Gives them the ID that waited again. What has it elsewhere takes one above all others, the same in every project.
inline constexpr std::uint64_t elsewhere_id = std::uint64_t{1} << 62;
void restore_ids(Project&, const std::vector<Renamed>&);
// Whether a version that waits in both holds the same in the same places, with the sources that it shares.
bool same_content(const Project&, const Project&, VariantId);
std::vector<VersionPlace> places_of(const Project&, VariantId);
std::vector<std::uint64_t> channels_of(const Project&, VariantId);
// Replaces what `target` plays in these places, or on these channels, with what `from` plays there.
void take_places(Project& target, const Project& from, const Project& target_original, const Project& from_original, const std::vector<VersionPlace>&);
void take_sounds(Project& target, const Project& from, const Project& from_original, const std::vector<std::uint64_t>& channels);

} // namespace kj
