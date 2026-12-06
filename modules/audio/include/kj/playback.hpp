#pragma once

#include <kj/project.hpp>
#include <span>

namespace kj {

struct PlaybackVoice {
    std::uint64_t begin, end, tail_end;
    double cycles_per_frame, radians_per_frame, level;
    Waveform waveform{Waveform::sine};
    unsigned attack{}, decay{};
    double sustain{1.0};
    bool reference{true};
};

struct PlaybackPlan {
    unsigned rate;
    TempoIndex timing;
    Tick length;
    std::uint64_t frames;
    std::vector<PlaybackVoice> voices;
    std::vector<std::uint64_t> subtree_end;
};

PlaybackPlan prepare_playback(const Project&, unsigned sample_rate, bool production = false);
PlaybackVoice prepare_voice(const Instrument&, unsigned rate, const NoteData&,
                            std::uint64_t begin, std::uint64_t end, bool production) noexcept;
float voice_sample(const PlaybackVoice&, unsigned rate, std::uint64_t frame) noexcept;
Tick playback_extent(const Project&) noexcept;
void mix_playback(const PlaybackPlan&, std::uint64_t first, std::span<float> output) noexcept;
void process_playback(const PlaybackPlan&, std::uint64_t first, std::span<float> output) noexcept;
Tick playback_tick(const PlaybackPlan&, std::uint64_t frame) noexcept;

} // namespace kj
