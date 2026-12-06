#pragma once

#include <kj/project.hpp>
#include <array>
#include <span>
#include <stop_token>

namespace kj {

inline constexpr std::size_t playback_max_voices = 8192;
inline constexpr std::size_t playback_block = 256;

struct PlaybackVoice {
    std::uint64_t begin, end, tail_end;
    double cycles_per_frame, radians_per_frame, level, production_level;
    Waveform waveform{Waveform::sine};
    unsigned attack{}, decay{};
    double sustain{1.0};
    bool reference{true};
    std::uint16_t channel{};
};

struct PlaybackPlan {
    unsigned rate;
    TempoIndex timing;
    Tick length;
    std::uint64_t frames;
    std::vector<PlaybackVoice> voices;
    std::vector<std::uint64_t> subtree_end;
    std::vector<TrackId> tracks;
};

struct StereoLevel { float left{}, right{}; };

struct MixPlan {
    std::vector<StereoLevel> tracks;
    float master{};
    bool production{};
};

struct MixScratch {
    std::array<std::uint16_t, playback_max_voices> first, next, active;
    std::array<float, playback_block> mono;
};

struct MixRamp {
    std::span<const StereoLevel> from;
    float master_from{};
    unsigned elapsed{}, duration{};
};

PlaybackPlan prepare_playback(const Project&, unsigned sample_rate, std::stop_token = {});
PlaybackVoice prepare_voice(const Instrument&, unsigned rate, const NoteData&,
                            std::uint64_t begin, std::uint64_t end) noexcept;
float voice_sample(const PlaybackVoice&, unsigned rate, std::uint64_t frame, bool production = false) noexcept;
MixPlan prepare_mix(const Project&, const PlaybackPlan&, bool force_production);
bool uses_production_mix(const Project&) noexcept;
float linear_gain(int gain) noexcept;
Tick playback_extent(const Project&) noexcept;
void process_playback(const PlaybackPlan&, std::uint64_t first, std::span<float> output) noexcept;
// Equal-size output spans of at most playback_block frames. Track peaks accumulate at the post-pan tap.
void mix_stereo(const PlaybackPlan&, const MixPlan&, std::uint64_t first, std::span<float> left,
                std::span<float> right, MixScratch&, std::span<StereoLevel> peaks = {},
                const MixRamp& ramp = {}) noexcept;
Tick playback_tick(const PlaybackPlan&, std::uint64_t frame) noexcept;

} // namespace kj
