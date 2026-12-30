#include "sound_versions.hpp"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

namespace kj {

SoundEditor::SoundEditor(Project& project, std::function<std::uint64_t()> entity, std::function<std::string(const DeviceState&)> device_type)
    : project_(project), entity_(std::move(entity)), device_type_(std::move(device_type)) {}

std::vector<std::uint64_t> SoundEditor::channels(const Project& project) {
    std::vector<std::uint64_t> all{0};
    for (const auto& track : project.tracks) all.push_back(track.id.value);
    for (const auto& group : project.groups) all.push_back(group.id.value);
    return all;
}

void SoundEditor::try_variant(const std::vector<std::uint64_t>& channels, VariantId variant) {
    for (const auto channel : channels) {
        StoredSound now(sound_of(project_, channel));
        auto sound = std::ranges::lower_bound(project_.sounds, channel, {}, &SoundPart::channel);
        if (sound == project_.sounds.end() || sound->channel != channel)
            sound = project_.sounds.insert(sound, SoundPart{{entity_()}, channel, {}, {}});
        sound->versions.insert(std::ranges::lower_bound(sound->versions, sound->active, {}, &SoundVersion::variant),
                               SoundVersion{sound->active, std::move(now)});
        sound->active = variant;
    }
}

bool SoundEditor::select_variant(const std::vector<std::uint64_t>& channels, VariantId variant) {
    bool found = false;
    const std::set wanted(channels.begin(), channels.end());
    for (auto& sound : project_.sounds) {
        if (!wanted.contains(sound.channel)) continue;
        found |= sound.active == variant;
        const auto chosen = std::ranges::find(sound.versions, variant, &SoundVersion::variant);
        if (chosen == sound.versions.end()) continue;
        found = true;
        const auto content = std::exchange(chosen->content, StoredSound(sound_of(project_, sound.channel)));
        chosen->variant = std::exchange(sound.active, variant);
        std::ranges::sort(sound.versions, {}, &SoundVersion::variant);
        put_in(sound.channel, *content);
    }
    return found;
}

void SoundEditor::put_in(std::uint64_t channel, SoundContent content) {
    if (!channel) {
        project_.master_gain = content.gain;
        project_.master_inserts = std::move(content.inserts);
        project_.master_effects_bypass = content.effects_bypass;
        project_.master_automation = std::move(content.automation);
        return;
    }
    if (const auto group = std::ranges::find(project_.groups, GroupId{channel}, &Group::id); group != project_.groups.end()) {
        group->gain = content.gain;
        group->inserts = std::move(content.inserts);
        group->effects_bypass = content.effects_bypass;
        group->automation = std::move(content.automation);
        return;
    }
    auto& track = *std::ranges::find(project_.tracks, TrackId{channel}, &Track::id);
    const auto before = device_type_(track.instrument);
    track.instrument = std::move(content.instrument);
    track.instrument_tags = std::move(content.instrument_tags);
    track.mix.gain = content.gain;
    track.mix.pan = content.pan;
    track.mix.inverted = content.inverted;
    track.output = content.output;
    track.sends = std::move(content.sends);
    track.inserts = std::move(content.inserts);
    track.effects_bypass = content.effects_bypass;
    // The lanes of the instrument stay: they belong to what the track plays.
    std::erase_if(track.automation, [](const Automation& lane) { return instrument_parameter(lane).empty(); });
    track.automation.insert(track.automation.end(), std::make_move_iterator(content.automation.begin()),
                            std::make_move_iterator(content.automation.end()));
    change_lanes(track, before);
}

void SoundEditor::change_lanes(Track& track, const std::string& before) {
    const auto now = device_type_(track.instrument);
    if (now == before) return;
    std::vector<Automation> sleeping;
    std::erase_if(track.automation, [&](Automation& lane) {
        if (instrument_parameter(lane).empty()) return false;
        lane.instrument = before;
        sleeping.push_back(std::move(lane));
        return true;
    });
    std::erase_if(track.asleep, [&](Automation& lane) {
        if (lane.instrument != now) return false;
        lane.instrument.clear();
        track.automation.push_back(std::move(lane));
        return true;
    });
    track.asleep.insert(track.asleep.end(), std::make_move_iterator(sleeping.begin()), std::make_move_iterator(sleeping.end()));
    for (auto& part : project_.parts)
        if (part.track == track.id)
            for (auto& version : part.versions)
                for (auto& lane : version.content.automation) {
                    if (lane.instrument.empty()) lane.instrument = before;
                    else if (lane.instrument == now) lane.instrument.clear();
                }
    forget_lanes(track);
}

void SoundEditor::forget_lanes(Track& track) {
    std::set<std::string> kept;
    for (const auto& sound : project_.sounds)
        if (sound.channel == track.id.value)
            for (const auto& version : sound.versions)
                if (!audio_only(version.content->instrument)) kept.insert(device_type_(version.content->instrument));
    const auto lost = [&](const Automation& lane) { return !lane.instrument.empty() && !kept.contains(lane.instrument); };
    std::erase_if(track.asleep, lost);
    for (auto& part : project_.parts)
        if (part.track == track.id)
            for (auto& version : part.versions) std::erase_if(version.content.automation, lost);
}

void edit_waiting_sounds(Project& project, const std::function<bool(std::uint64_t, SoundContent&)>& change) {
    for (auto& sound : project.sounds)
        for (auto& version : sound.versions) {
            auto content = *version.content;
            if (change(sound.channel, content)) version.content = StoredSound(std::move(content));
        }
}

} // namespace kj
