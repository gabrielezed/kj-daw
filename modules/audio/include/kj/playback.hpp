#pragma once

#include <kj/project.hpp>
#include <span>

namespace kj {

struct PlaybackVoice {
    std::uint64_t begin, end, through;
    double radians, level;
};

struct PlaybackPlan {
    unsigned rate;
    TempoIndex timing;
    Tick length;
    std::uint64_t frames;
    std::vector<PlaybackVoice> voices;
};

PlaybackPlan prepare_playback(const Project&, unsigned sample_rate);
Tick playback_extent(const Project&) noexcept;
void process_playback(const PlaybackPlan&, std::uint64_t first, std::span<float> output) noexcept;
Tick playback_tick(const PlaybackPlan&, std::uint64_t frame) noexcept;

} // namespace kj
