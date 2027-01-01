#pragma once

#include <kj/mix_execution.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <span>

namespace kj {

// Fixed participant pool for the dependency-aware mix scheduler. Created and destroyed off the
// audio callback and owned explicitly by its caller. `workers` counts every participant including
// the calling thread (the ADR-044 worker 0); one helper thread is created for each other participant.
struct MixPoolOptions {
    unsigned workers{1};
    // A helper spins briefly after each job, within this time window, before sleeping in atomic::wait.
    std::chrono::microseconds active_spin{2000};
    // Maximum pause iterations per wake loop; zero disables spinning (always block in wait).
    unsigned spin_iterations{1'000'000};
    // Best-effort real-time priority for helpers, requested once at their startup.
    bool realtime_priority{};
    // Diagnostics and pool tests: do not spawn helpers, or delay their first loop.
    bool start_workers{true};
    std::chrono::microseconds start_delay{};
};

// Counters read by transport status. Advisory snapshots; all fields are atomic in the pool.
struct MixPoolStats {
    std::uint64_t scheduledBlocks{}, serialBlocks{}, deadlineFallbacks{}, helperNodes{}, callerNodes{};
    unsigned priorityFailures{};
};

class MixPool {
public:
    using RunNode = void (*)(void* context, unsigned worker, std::uint32_t node) noexcept;

    explicit MixPool(MixPoolOptions options = {});
    ~MixPool();
    MixPool(const MixPool&) = delete;
    MixPool& operator=(const MixPool&) = delete;

    unsigned workers() const noexcept;

    // Executes every active node once, after its active predecessors. The calling thread is worker
    // 0 and always finishes the job alone if helpers never wake. Returns false for an invalid graph.
    // With a non-zero deadline, helpers stop taking new nodes at the deadline and worker 0 executes
    // the ready remainder itself; a node a helper already popped is run and joined. A node is never
    // returned to the ready stack, so every node enters it once per job.
    bool run(const MixExecution& execution, std::span<const std::uint8_t> active, void* context,
             RunNode run_node, std::chrono::steady_clock::time_point deadline = {}) noexcept;
    // Asks helpers to leave after their current node. The calling thread still finishes the active job.
    void request_stop() noexcept;
    // The caller passed this pool to a mix that stayed on the direct serial path (threshold or fallback).
    void record_serial() noexcept;
    MixPoolStats stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace kj
