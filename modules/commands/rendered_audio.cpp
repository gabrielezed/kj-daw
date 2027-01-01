#include <kj/rendered_audio.hpp>
#include <kj/song_versions.hpp>

#include <algorithm>

namespace kj {
namespace {

const std::string* channel_name(const Project& project, std::uint64_t channel) {
    static const std::string master = "Master";
    if (!channel) return &master;
    const auto track = std::ranges::find(project.tracks, TrackId{channel}, &Track::id);
    if (track != project.tracks.end()) return &track->name;
    const auto group = std::ranges::find(project.groups, GroupId{channel}, &Group::id);
    return group != project.groups.end() ? &group->name : nullptr;
}

std::string rendered_name(std::string name, std::string_view suffix = " (rendered)") {
    if (valid_name(name + std::string(suffix))) return name + std::string(suffix);
    // Shortens a long name to whole characters.
    do {
        while (!name.empty() && (static_cast<unsigned char>(name.back()) & 0xc0) == 0x80) name.pop_back();
        if (!name.empty()) name.pop_back();
    } while (!name.empty() && !valid_name(name + std::string(suffix)));
    return name + std::string(suffix);
}

} // namespace

RenderPlacement checked_placement(const Project& project, RenderPlacement placement) {
    const auto* name = channel_name(project, placement.channel);
    if (!name) throw Error(ErrorCode::missing, "The track or group does not exist");
    if (placement.mute_original && !placement.channel) throw Error(ErrorCode::invalid, "The master cannot be muted by its own render");
    if (placement.keep) {
        if (placement.channel || placement.before_effects || placement.mute_original)
            throw Error(ErrorCode::invalid, "The kept audio of a version is the whole song, after the master");
        placement.place = false;
        const auto variant = std::ranges::find(project.part_variants, *placement.keep, &PartVariant::id);
        if (placement.keep->value && variant == project.part_variants.end()) throw Error(ErrorCode::missing, "Unknown variant " + std::to_string(placement.keep->value));
        if (placement.name.empty()) placement.name = rendered_name(placement.keep->value ? variant->name : "Original", " (kept)");
    }
    if (placement.name.empty()) placement.name = rendered_name(*name);
    if (!valid_name(placement.name)) throw Error(ErrorCode::invalid, "Invalid audio asset name");
    return placement;
}

Project song_to_keep(const Project& project, VariantId variant, const DeviceCatalog& devices) {
    return !variant.value && song_versions(project).empty() ? project : song_with_version(project, variant, devices);
}

std::vector<Command> forget_commands(const Project& project, VariantId variant) {
    const auto* kept = find_kept_audio(project, variant);
    if (!kept) throw Error(ErrorCode::missing, "This variant keeps no audio");
    std::vector<Command> commands{ForgetAudio{variant}};
    auto rest = project;
    std::erase_if(rest.kept_audio, [&](const KeptAudio& each) { return each.variant == variant; });
    if (!uses_audio_asset(rest, kept->asset)) commands.emplace_back(RemoveAudioAsset{kept->asset});
    return commands;
}

std::vector<Command> placement_commands(const Project& current, const Project& rendered, const RenderPlacement& placement,
                                        Tick start, std::shared_ptr<const AudioAssetContent> content) {
    if (!channel_name(current, placement.channel))
        throw Error(ErrorCode::conflict, "The rendered track or group was removed during the render, so nothing was added");
    if (placement.place && current.tempos != rendered.tempos)
        throw Error(ErrorCode::conflict, "The tempo changed during the render, so the audio would no longer be in time. Render again");
    if (!content) throw Error(ErrorCode::invalid, "The render produced no audio");
    const auto original = std::ranges::find(current.tracks, TrackId{placement.channel}, &Track::id);
    const bool track = placement.channel && original != current.tracks.end();
    const auto frames = content->metadata().frames;
    std::vector<Command> commands{AdmitAudioAsset{placement.name, std::move(content)}};
    if (placement.keep) {
        if (placement.keep->value && std::ranges::find(current.part_variants, *placement.keep, &PartVariant::id) == current.part_variants.end())
            throw Error(ErrorCode::conflict, "The variant was removed during the render, so nothing was kept");
        if (find_kept_audio(current, *placement.keep)) std::ranges::move(forget_commands(current, *placement.keep), std::back_inserter(commands));
        commands.emplace_back(KeepAudio{*placement.keep, {current.next_asset_id}, placement.time});
        return commands;
    }
    if (placement.place) {
        const TrackId added{current.next_id};
        commands.emplace_back(AddTrack{placement.name});
        commands.emplace_back(RemoveInstrument{added});
        commands.emplace_back(AddAudioRegion{added, {current.next_asset_id}, start, 0, frames});
        if (track) {
            const auto siblings = std::ranges::count(current.tracks.begin(), original, original->parent, &Track::parent);
            commands.emplace_back(MoveTrack{added, original->parent, static_cast<std::size_t>(siblings) + 1});
            // Moving it into the parent already sent it there.
            if (original->output.value != original->parent.value) commands.emplace_back(SetOutput{added, original->output});
            // The audio already carries the fader, so a send that skipped it takes that gain back. IDs follow the track and its item.
            SendId copy{current.next_id + 2};
            for (const auto& send : original->sends) {
                const auto carried = send.pre && !placement.before_effects ? original->mix.gain : 0;
                const auto gain = send.gain < min_gain ? silent_gain : std::clamp(send.gain - carried, min_gain, max_gain);
                commands.emplace_back(AddSend{added, send.destination, gain, send.pre});
                if (!send.enabled) commands.emplace_back(SetSendEnabled{copy, false});
                ++copy.value;
            }
        }
    }
    if (!placement.mute_original) return commands;
    if (track) commands.emplace_back(SetTrackMute{{placement.channel}, true});
    else commands.emplace_back(SetGroupGain{{placement.channel}, silent_gain});
    if (!placement.place || placement.before_effects) return commands;
    // Effects that listened to the original after its fader would hear silence. They follow the audio that replaced it.
    const auto follow = [&](std::uint64_t channel, const std::vector<Insert>& inserts) {
        for (const auto& insert : inserts)
            if (insert.key.channel == placement.channel && !insert.key.pre)
                commands.emplace_back(SetInsertKey{channel, insert.id, {current.next_id, false}});
    };
    for (const auto& each : current.tracks) follow(each.id.value, each.inserts);
    for (const auto& each : current.groups) follow(each.id.value, each.inserts);
    follow(0, current.master_inserts);
    return commands;
}

} // namespace kj
