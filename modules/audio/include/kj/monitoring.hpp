#pragma once

#include <kj/playback.hpp>

#include <vector>

namespace kj {

// AUDIO-005, ADR-101: a musician hears the input through a small plan of its own, whether the transport runs or not. It holds only
// the monitored tracks with their effects, fader, pan, polarity and mute, straight to the master gain. Groups, sends, keys,
// automation and master effects belong to the arrangement and stay out. Tracks never wait for each other, so a slow
// effect on one does not delay the rest.

// The monitored tracks as a project, with the tempo and meter at one place for the effects that follow them. No track when
// nothing is monitored.
Project monitoring_project(const Project&, Tick at = {});
bool monitors(const Project&) noexcept;

struct LatentInsert {
    TrackId track;
    SlotId slot;
    unsigned latency; // Frames.
    bool operator==(const LatentInsert&) const = default;
};
// What the effects of one track may add to the latency of the audio device. An oversampled distortion fits, a look-ahead of
// several milliseconds does not.
inline constexpr double monitoring_delay_ms = 2;
// Takes the effects of a track in order and leaves out each one that no longer fits. `skipped` names them.
MixPlan prepare_monitoring_mix(const Project& monitoring, const PlaybackPlan&, std::vector<LatentInsert>* skipped = nullptr);

} // namespace kj
