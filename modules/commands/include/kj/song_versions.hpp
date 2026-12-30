#pragma once

#include <kj/session.hpp>
#include <kj/song_version.hpp>

#include <span>
#include <string>
#include <vector>

namespace kj {

// VARIANT-004 (ADR-131): a variant of the song as a whole, to deliver it beside others. ID zero is Original.
struct SongVersion {
    VariantId variant;
    std::string name;
    bool mix{};  // A sound of several channels, or Original when sounds have variants.
    bool away{}; // Put away by the musician.
    bool operator==(const SongVersion&) const = default;
};

// Original first, then the variants in their order. Empty when nothing in the song has variants.
std::vector<SongVersion> song_versions(const Project&);
// The whole mixes that are not put away. Without two of them, every variant that is not put away.
std::vector<VariantId> suggested_versions(std::span<const SongVersion>);
// The song with this variant wherever a sound or a part has it. The rest stays as it plays. Original stands for the
// sounds, and for the parts in a song whose sounds have no variants.
Project song_with_version(const Project&, VariantId, const DeviceCatalog&);
// The variants to deliver, in the order of song_versions. None takes the suggested ones. Throws for unknown and repeated ones.
std::vector<SongVersion> chosen_versions(const Project&, std::span<const VariantId>);
std::vector<ExportVersion> versions_to_export(const Project&, std::span<const VariantId>, const DeviceCatalog&);

} // namespace kj
