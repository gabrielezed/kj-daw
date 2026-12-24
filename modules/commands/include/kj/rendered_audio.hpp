#pragma once

#include <kj/session.hpp>

namespace kj {

// Where a rendered channel goes in its own project (ADR-075).
struct RenderPlacement {
    std::uint64_t channel{};  // The rendered track or group, or zero for the master.
    bool before_effects{};
    std::string name{};       // Of the asset and the new track. Empty: named after the channel.
    bool place{true};         // Adds an audio-only track, right after the rendered one, that plays the asset where it was rendered.
    bool mute_original{};     // Mutes the track, or turns the fader of a group down to silence.
};

// Completes the name and throws for a missing channel or an impossible choice, before anything is rendered.
RenderPlacement checked_placement(const Project&, RenderPlacement);

// The one edit that admits the audio and does what the placement asks. `rendered` is the project the audio came from;
// throws conflict when `current` no longer has the channel or its tempo map moved. With `place`, the first created ID is
// the track and the second its audio item.
std::vector<Command> placement_commands(const Project& current, const Project& rendered, const RenderPlacement&, Tick start,
                                        std::shared_ptr<const AudioAssetContent>);

} // namespace kj
