#include <kj/song_versions.hpp>

#include <algorithm>
#include <set>

namespace kj {
namespace {

bool holds(const SoundPart& sound, VariantId id) {
    return sound.active == id || std::ranges::find(sound.versions, id, &SoundVersion::variant) != sound.versions.end();
}
bool holds(const Part& part, VariantId id) {
    return part.active == id || std::ranges::find(part.versions, id, &PartVersion::variant) != part.versions.end();
}

} // namespace

std::vector<SongVersion> song_versions(const Project& project) {
    if (project.sounds.empty() && project.parts.empty()) return {};
    std::vector<SongVersion> result{{{}, "Original", !project.sounds.empty(), false}};
    for (const auto& variant : project.part_variants)
        result.push_back({variant.id, variant.name,
                          std::ranges::count_if(project.sounds, [&](const auto& sound) { return holds(sound, variant.id); }) > 1, variant.away});
    return result;
}

std::vector<VariantId> suggested_versions(std::span<const SongVersion> versions) {
    std::vector<VariantId> mixes, all;
    for (const auto& version : versions) {
        if (version.away) continue;
        all.push_back(version.variant);
        if (version.mix) mixes.push_back(version.variant);
    }
    return mixes.size() > 1 ? mixes : all;
}

Project song_with_version(const Project& project, VariantId variant, const DeviceCatalog& devices) {
    if (variant.value && std::ranges::find(project.part_variants, variant, &PartVariant::id) == project.part_variants.end())
        throw Error(ErrorCode::missing, "Unknown variant " + std::to_string(variant.value));
    std::vector<Command> choice;
    const auto held = [&](const auto& parts) { return std::ranges::any_of(parts, [&](const auto& part) { return holds(part, variant); }); };
    if (held(project.sounds)) choice.push_back(SelectSound{{}, variant});
    if ((variant.value || project.sounds.empty()) && held(project.parts)) {
        // A track may have several parts with this variant, and a batch names at most 1,024 tracks.
        std::vector<TrackId> tracks;
        for (const auto& part : project.parts)
            if (holds(part, variant) && std::ranges::find(tracks, part.track) == tracks.end()) tracks.push_back(part.track);
        for (std::size_t first = 0; first < tracks.size(); first += max_batch)
            choice.push_back(SelectVariant{{tracks.begin() + static_cast<std::ptrdiff_t>(first),
                                            tracks.begin() + static_cast<std::ptrdiff_t>(std::min(tracks.size(), first + max_batch))}, {}, {}, variant});
    }
    if (choice.empty()) throw Error(ErrorCode::missing, "This song has no variants");
    const Session session(project, devices);
    return *session.preview(session.snapshot().revision, choice).state.project;
}

std::vector<SongVersion> chosen_versions(const Project& project, std::span<const VariantId> wanted) {
    auto versions = song_versions(project);
    if (versions.empty()) throw Error(ErrorCode::missing, "This song has no variants. Try one first: variants.try-sound");
    const auto suggested = wanted.empty() ? suggested_versions(versions) : std::vector<VariantId>{};
    const std::span<const VariantId> list = wanted.empty() ? std::span<const VariantId>(suggested) : wanted;
    const std::set<VariantId> chosen(list.begin(), list.end());
    if (chosen.size() != list.size()) throw Error(ErrorCode::invalid, "Name each variant once");
    for (const auto id : chosen)
        if (std::ranges::find(versions, id, &SongVersion::variant) == versions.end())
            throw Error(ErrorCode::missing, "Unknown variant " + std::to_string(id.value));
    std::erase_if(versions, [&](const SongVersion& version) { return !chosen.contains(version.variant); });
    return versions;
}

std::vector<ExportVersion> versions_to_export(const Project& project, std::span<const VariantId> wanted, const DeviceCatalog& devices) {
    std::vector<ExportVersion> result;
    for (auto& version : chosen_versions(project, wanted))
        result.push_back({version.variant.value, std::move(version.name),
                          std::make_shared<const Project>(song_with_version(project, version.variant, devices))});
    return result;
}

} // namespace kj
