#pragma once

#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <functional>

namespace kj {

struct ProductionRender {
    PlaybackPlan plan;
    MixPlan mix;
    TickRange ticks;
    std::uint64_t start, end, work;
    std::uint64_t warm_start{};
};

struct ProductionLevels {
    std::uint64_t left_over{}, right_over{};
};

ProductionRender prepare_production_render(const Project&, const RenderConfig&, const DeviceCatalog&,
                                           bool retain_pcm, std::stop_token);

// Sequential consumer of the production mix. Each block contains interleaved PCM16.
ProductionLevels process_production_render(const ProductionRender&, std::size_t block_frames,
    std::stop_token, const std::function<void(std::span<const std::int16_t>)>&);

} // namespace kj
