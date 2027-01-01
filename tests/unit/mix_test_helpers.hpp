#pragma once

#include <kj/mix_execution.hpp>
#include <kj/mix_pool.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

namespace kj::test {

// Runs a two-branch job in which the calling thread's first node waits, bounded, until a helper
// takes the other ready branch. This starts and warms the helper threads before a very short mix
// block, so tests that verify helper participation do not depend on OS wake-up timing.
inline bool warm_mix_helpers(MixPool& pool) {
    if (pool.workers() <= 1) return true;
    MixExecution graph;
    graph.nodes.resize(3);
    graph.master_node = 2;
    graph.nodes[0].kind = MixNodeKind::track;
    graph.nodes[0].index = 0;
    graph.nodes[0].successors = {2};
    graph.nodes[1].kind = MixNodeKind::track;
    graph.nodes[1].index = 1;
    graph.nodes[1].successors = {2};
    graph.nodes[2].kind = MixNodeKind::master;
    graph.nodes[2].index = 0;
    graph.nodes[2].predecessors = {0, 1};
    graph.nodes[2].predecessor_count = 2;
    graph.serial_order = {0, 1, 2};
    struct Context {
        std::atomic<bool> helper_ran{false};
    } context;
    const std::array<std::uint8_t, 3> active{1, 1, 1};
    const bool completed = pool.run(graph, active, &context,
        [](void* raw, unsigned worker, std::uint32_t) noexcept {
            auto& state = *static_cast<Context*>(raw);
            if (worker != 0) {
                state.helper_ran.store(true, std::memory_order_release);
                return;
            }
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2'000);
            while (!state.helper_ran.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < until)
                std::this_thread::yield();
        });
    return completed && context.helper_ran.load(std::memory_order_acquire);
}

} // namespace kj::test
