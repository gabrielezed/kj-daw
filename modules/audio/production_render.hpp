#pragma once

#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <algorithm>
#include <cmath>
#include <functional>

namespace kj {

struct ProductionRender {
    PlaybackPlan plan;
    MixPlan mix;
    TickRange ticks;
    std::uint64_t start, end, work;
    std::uint64_t warm_start{};
    std::uint64_t ring_end{}; // How far a streamed export may follow effects that still sound at `end` (ADR-070).
};

struct ProductionLevels {
    std::uint64_t left_over{}, right_over{};
};

ProductionRender prepare_production_render(const Project&, const RenderConfig&, const DeviceCatalog&,
                                           bool retain_pcm, std::stop_token);

// Receives every channel and group for the mix frames that start at `first`, warm-up included: after its fader in
// `outputs` and before its inserts in `sources`, as MixScratch describes them.
struct ChannelObserver {
    std::span<StereoBlock> outputs{};
    std::function<void(std::uint64_t first, std::size_t frames)> block{};
    std::span<StereoBlock> sources{};
};
// Asked at `end` and after each later block: whether the sound still has to be followed, up to `ring_end`.
using StillRinging = std::function<bool()>;

inline std::int16_t quantize_pcm16(float sample) noexcept {
    return static_cast<std::int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767));
}

// Sequential consumer of the production mix: left and right samples before clamping or quantization.
void process_production_mix(const ProductionRender&, std::size_t block_frames, std::stop_token,
    const std::function<void(std::span<const float>, std::span<const float>)>&, const ChannelObserver& = {},
    const StillRinging& = {});

// The same mix as PCM16. Each block contains interleaved PCM16.
ProductionLevels process_production_render(const ProductionRender&, std::size_t block_frames,
    std::stop_token, const std::function<void(std::span<const std::int16_t>)>&, const ChannelObserver& = {});

} // namespace kj
