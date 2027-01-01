#pragma once

#include <kj/playback.hpp>

#include <array>
#include <chrono>
#include <vector>

namespace kj {

// Scratch owned by one mix worker. The large plan-sized arrays live in MixWorkspace;
// the per-node buffers, event scratch and parameter points belong to the worker only.
struct MixNodeScratch {
    std::array<float, playback_block> mono{}, right{};
    std::array<float, playback_block> edge_left{}, edge_right{}, send_left{}, send_right{}, dry_left{}, dry_right{};
    std::vector<ProcessorEvent> events{};
    std::vector<ProcessorParameter> parameters{};
    std::chrono::steady_clock::time_point deadline{};
};

} // namespace kj
