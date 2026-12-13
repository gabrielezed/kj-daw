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
    PreparedNote note;
    std::uint16_t channel{};
    float mono_scale{1};
};

struct PlaybackPlan {
    unsigned rate;
    TempoIndex timing;
    Tick length;
    std::uint64_t frames;
    std::vector<PlaybackVoice> voices;
    std::vector<std::uint64_t> subtree_end;
    std::vector<TrackId> tracks;
    std::vector<TrackId> unavailable{};
    std::string historical_type{}, default_type{};
    float historical_scale{1};
};

struct StereoLevel { float left{}, right{}; };

struct MixPlan {
    std::vector<StereoLevel> tracks;
    float master{};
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

PlaybackPlan prepare_playback(const Project&, unsigned sample_rate, const DeviceCatalog&,
                              std::stop_token = {});
PlaybackPlan prepare_pattern_playback(const Project&, PatternId, unsigned sample_rate, const DeviceCatalog&);
PreparedNote prepare_audition(const DeviceCatalog&, const DeviceState&, unsigned rate, unsigned pitch, unsigned velocity,
                              const Project* = nullptr);
PreparedNote prepare_asset_audition(const AudioAsset&, unsigned rate);
bool same_audio_bindings(const Project&, const Project&) noexcept;
MixPlan prepare_mix(const Project&, const PlaybackPlan&, bool force_production);
float linear_gain(int gain) noexcept;
Tick playback_extent(const Project&) noexcept;
void process_playback(const PlaybackPlan&, std::uint64_t first, std::span<float> output) noexcept;
// Equal-size output spans of at most playback_block frames. Track peaks accumulate at the post-pan tap.
void mix_stereo(const PlaybackPlan&, const MixPlan&, std::uint64_t first, std::span<float> left,
                std::span<float> right, MixScratch&, std::span<StereoLevel> peaks = {},
                const MixRamp& ramp = {}) noexcept;
Tick playback_tick(const PlaybackPlan&, std::uint64_t frame) noexcept;

} // namespace kj
