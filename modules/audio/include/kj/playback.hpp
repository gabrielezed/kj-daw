#pragma once

#include <kj/project.hpp>
#include <kj/processor_domain.hpp>
#include <array>
#include <atomic>
#include <span>
#include <stop_token>

namespace kj {

inline constexpr std::size_t playback_max_tracks = 8192;
inline constexpr std::size_t playback_max_occurrences = 262'144;
inline constexpr std::size_t playback_max_simultaneous = 64;
inline constexpr std::size_t playback_block = 256;
inline constexpr std::size_t playback_max_effect_lanes = 64;
// Reported effect tails beyond this bound do not extend the arrangement.
inline constexpr unsigned playback_effect_tail_seconds = 10;

struct PlaybackVoice {
    std::uint64_t begin, end, tail_end;
    PreparedNote note;
    std::uint16_t channel{};
    float mono_scale{1};
};

struct ProcessorTrack : ProcessorLease {
    struct Event { std::uint64_t frame; ProcessorEvent message; };
    std::vector<Event> events;
    std::uint16_t channel{};
    unsigned latency{};
    std::uint64_t next{~std::uint64_t{}};
};
// A retained processor insert on one track or group. Latency is reported, not compensated.
struct EffectLane : ProcessorLease {
    std::uint64_t owner{};
    SlotId slot{};
    unsigned latency{};
    std::uint64_t next{~std::uint64_t{}};
};
struct MusicalBoundary {
    std::uint64_t frame;
    unsigned tempo;
    Meter meter;
};

struct PreparedRegion {
    std::shared_ptr<const AudioAssetContent> content;
    std::uint64_t begin, end;
    std::uint16_t channel;
    std::uint64_t offset{}, frames{};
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
    std::vector<std::unique_ptr<ProcessorTrack>> processors{};
    std::vector<MusicalBoundary> boundaries{};
    bool looping{};
    std::size_t processor_notes{};
    std::vector<const EffectProvider*> effects{};
    std::vector<PreparedRegion> regions{};
    std::vector<std::unique_ptr<EffectLane>> effect_lanes{};
    std::vector<std::uint16_t> effect_channels{};
};

// Lock-free single-producer, single-consumer copy of one processor insert's input for an open editor.
// The audio callback writes and drops audio when full. The message thread reads.
struct EffectTap {
    static constexpr std::size_t capacity = std::size_t{1} << 15;
    std::atomic<std::uint64_t> slot{}; // Slot IDs are unique within a project. Zero disables the tap.
    std::array<float, capacity> left{}, right{};
    std::atomic<std::size_t> head{}, tail{};
    void write(std::span<const float> l, std::span<const float> r) noexcept;
    std::size_t read(std::span<float> l, std::span<float> r) noexcept;
    void clear() noexcept { tail.store(head.load()); }
};

struct EffectStage {
    StereoKernel kernel{};
    EffectLane* lane{};
};

struct StereoLevel { float left{}, right{}; };

struct ChannelRoute {
    std::size_t output{max_groups}, send{max_groups};
    float send_gain{};
    std::vector<EffectStage> chain{};
};

struct GroupMix {
    GroupId id;
    float gain;
    std::vector<EffectStage> chain;
};

struct MixPlan {
    std::vector<StereoLevel> tracks;
    float master{};
    std::vector<ChannelRoute> routes{};
    std::vector<GroupMix> groups{};
    std::vector<EffectStage> master_chain{}; // Before the master gain.
};

struct MixScratch {
    // Every overlapping occurrence occupies at least one frame in this block.
    static constexpr auto block_occurrences = playback_max_simultaneous * playback_block;
    std::array<std::uint16_t, playback_max_tracks> first, active;
    std::array<std::uint16_t, block_occurrences> next;
    std::array<std::uint32_t, block_occurrences> voice;
    std::array<float, playback_block> mono, right;
    std::array<ProcessorEvent, 512> events;
    struct Bus { std::array<float, playback_block> left, right; };
    std::array<Bus, max_groups> buses;
};

struct MixRamp {
    std::span<const StereoLevel> from;
    float master_from{};
    unsigned elapsed{}, duration{};
};

PlaybackPlan prepare_playback(const Project&, unsigned sample_rate, const DeviceCatalog&,
                              std::stop_token = {}, bool offline = false, ProcessorDomain* = nullptr);
PlaybackPlan prepare_retained_render(const Project&, unsigned sample_rate, const DeviceCatalog&,
                                     std::stop_token, ProcessorDomain* = nullptr);
PlaybackPlan prepare_pattern_playback(const Project&, PatternId, unsigned sample_rate, const DeviceCatalog&,
                                      std::stop_token = {}, ProcessorDomain* = nullptr);
PreparedNote prepare_audition(const DeviceCatalog&, const DeviceState&, unsigned rate, unsigned pitch, unsigned velocity,
                              const Project* = nullptr);
PreparedNote prepare_asset_audition(const AudioAsset&, unsigned rate);
bool same_audio_bindings(const Project&, const Project&) noexcept;
// True when both projects request the same retained effect processors, so prepared lanes can be reused.
bool same_effect_lanes(const Project&, const Project&);
bool uses_processor_effects(const Project&, const DeviceCatalog&);
MixPlan prepare_mix(const Project&, const PlaybackPlan&, bool force_production);
float linear_gain(int gain) noexcept;
Tick playback_extent(const Project&);
void process_playback(const PlaybackPlan&, std::uint64_t first, std::span<float> output) noexcept;
// Equal-size output spans of at most playback_block frames. Track peaks accumulate at the post-pan tap.
void mix_stereo(const PlaybackPlan&, const MixPlan&, std::uint64_t first, std::span<float> left,
                std::span<float> right, MixScratch&, std::span<StereoLevel> peaks = {},
                const MixRamp& ramp = {}, EffectTap* tap = nullptr) noexcept;
Tick playback_tick(const PlaybackPlan&, std::uint64_t frame) noexcept;

} // namespace kj
