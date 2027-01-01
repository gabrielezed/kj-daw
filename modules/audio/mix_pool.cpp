#include <kj/mix_pool.hpp>
#include <kj/playback.hpp>
#include <kj/thread_priority.hpp>

#include "subnormal.hpp"

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace kj {
namespace {

constexpr std::uint32_t sentinel = 0xffffffffu;
constexpr std::size_t max_nodes = static_cast<std::size_t>(playback_max_tracks) + max_groups + 1;

void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

} // namespace

struct MixPool::Impl {
    enum class NodeRun { none, ran, deadline };

    MixPoolOptions options;
    unsigned participants{};
    std::vector<std::thread> helpers;
    std::atomic<bool> stop{false};

    // Publication handshake between the single caller and helpers. All job fields are written
    // before the sequential-consistency store `closed = false` and the release/SC generation
    // increment; a helper that enters loads them only after `active++` and `closed == false`.
    // On finish the caller stores `closed = true` and waits for `active == 0`, so no helper can
    // read or write any job field after run() returns. The active/closed pair is sequential
    // consistency so a helper waking late either sees the closed job and leaves without touching
    // it, or is already counted in active and drained before the caller returns.
    std::atomic<std::uint64_t> generation{0};
    std::atomic<bool> closed{true};
    std::atomic<std::uint32_t> active{0};
    // Helpers with an index at or above this limit stay out of the current job instead of spinning
    // for ready work. The limit is the number of active nodes, so excess threads never steal CPU
    // from the threads that run them (important with hyper-threading or more workers than tracks).
    std::atomic<unsigned> job_worker_limit{0};
    // Steady-clock nanoseconds until which helpers may spin after a published job. Zero means no
    // active stream: workers block in atomic::wait instead of burning a core.
    std::atomic<std::uint64_t> active_until_ns{0};

    const MixExecution* execution{};
    void* job_context{};
    RunNode run_node{};
    std::vector<std::uint8_t> active_flags;
    std::chrono::steady_clock::time_point job_deadline{};
    // Set by the caller once the live deadline passed: helpers stop taking new nodes and the
    // caller executes the ready remainder itself.
    std::atomic<bool> deadline_hit{false};

    std::atomic<std::uint64_t> scheduled{0}, serial{0}, deadline_fallbacks{0}, helper_nodes{0}, caller_nodes{0};
    std::atomic<unsigned> priority_failures{0};

    // Ready-node scheduler. `remaining[n]` counts active predecessors not finished yet.
    // Initial counts and the ready stack are built by the caller before publication. A
    // predecessor's node completion is published with release on `completed`; successors are
    // released on the Treiber stack `ready_head` (release CAS after writing next_ready and the
    // node's output ports). A worker pops with acquire CAS, so it sees every predecessor's output
    // and `port_active` writes. The last predecessor's acq_rel fetch_sub reads the release
    // sequence of the earlier fetch_subs, chaining all predecessors' writes before the push.
    std::vector<std::atomic<std::uint32_t>> remaining;
    std::vector<std::uint32_t> next_ready;
    std::atomic<std::uint32_t> ready_head{sentinel};
    std::atomic<std::uint32_t> active_nodes{0};
    std::atomic<std::uint32_t> completed{0};

    explicit Impl(MixPoolOptions requested)
        : options(requested), participants(std::max(1u, requested.workers)),
          active_flags(max_nodes, 0), remaining(max_nodes), next_ready(max_nodes, sentinel) {
        for (std::size_t i = 0; i < max_nodes; ++i) remaining[i].store(0, std::memory_order_relaxed);
        if (!options.start_workers) return;
        helpers.reserve(participants - 1);
        for (unsigned worker = 1; worker < participants; ++worker)
            helpers.emplace_back([this, worker] { worker_loop(worker); });
    }

    ~Impl() {
        request_stop();
        for (auto& helper : helpers) if (helper.joinable()) helper.join();
    }

    bool deadline_timed_out() const noexcept {
        return job_deadline != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= job_deadline;
    }
    bool deadline_active() const noexcept { return job_deadline != std::chrono::steady_clock::time_point{}; }

    void request_stop() noexcept {
        stop.store(true, std::memory_order_release);
        // Publish a generation change so a helper blocked in atomic::wait observes stop.
        generation.fetch_add(1, std::memory_order_release);
        generation.notify_all();
    }

    void push_ready(std::uint32_t node) noexcept {
        auto head = ready_head.load(std::memory_order_relaxed);
        for (;;) {
            next_ready[node] = head;
            // Release publishes the node's output writes and next_ready before the stack head.
            if (ready_head.compare_exchange_weak(head, node, std::memory_order_release, std::memory_order_relaxed))
                return;
        }
    }

    std::uint32_t pop_ready() noexcept {
        auto head = ready_head.load(std::memory_order_acquire);
        while (head != sentinel) {
            const auto next = next_ready[head];
            if (ready_head.compare_exchange_weak(head, next, std::memory_order_acq_rel, std::memory_order_acquire))
                return head;
        }
        return sentinel;
    }

    NodeRun run_one(unsigned worker) noexcept {
        // Check the deadline before taking a node. A popped node is always run: returning it to
        // the stack would allow the same node to be pushed twice in one job, which breaks the
        // single-word Treiber stack (ABA) and races on next_ready. A helper may therefore run at
        // most the node it already popped after the deadline; worker 0 runs the ready remainder.
        if (worker != 0 && deadline_active() &&
            (deadline_hit.load(std::memory_order_acquire) || deadline_timed_out()))
            return NodeRun::deadline;
        const auto node = pop_ready();
        if (node == sentinel) return NodeRun::none;
        if (worker == 0) caller_nodes.fetch_add(1, std::memory_order_relaxed);
        else helper_nodes.fetch_add(1, std::memory_order_relaxed);
        run_node(job_context, worker, node);
        // Release publishes node outputs and node_valid before successors can observe completion.
        completed.fetch_add(1, std::memory_order_acq_rel);
        for (const auto successor : execution->nodes[node].successors) {
            if (successor >= active_flags.size() || !active_flags[successor]) continue;
            if (remaining[successor].fetch_sub(1, std::memory_order_acq_rel) == 1) push_ready(successor);
        }
        return NodeRun::ran;
    }

    void run_ready(unsigned worker, bool caller) noexcept {
        unsigned idle = 0;
        if (caller) {
            bool fallback = false;
            for (;;) {
                if (completed.load(std::memory_order_acquire) == active_nodes.load(std::memory_order_acquire)) return;
                if (!fallback && deadline_active() &&
                    (deadline_hit.load(std::memory_order_acquire) || deadline_timed_out())) {
                    fallback = true;
                    if (!deadline_hit.exchange(true, std::memory_order_acq_rel))
                        deadline_fallbacks.fetch_add(1, std::memory_order_relaxed);
                }
                if (run_one(worker) == NodeRun::ran) {
                    idle = 0;
                    continue;
                }
                if (completed.load(std::memory_order_acquire) == active_nodes.load(std::memory_order_acquire)) return;
                // A stopped or late helper never blocks completion: worker 0 runs every remaining
                // ready node itself. A node already in flight on a helper is joined by finish().
                if (++idle < 1000) cpu_relax();
                else std::this_thread::yield();
            }
        }
        for (;;) {
            if (closed.load(std::memory_order_seq_cst) || stop.load(std::memory_order_acquire)) return;
            const auto result = run_one(worker);
            if (result == NodeRun::ran) {
                idle = 0;
                continue;
            }
            if (result == NodeRun::deadline) return;
            if (closed.load(std::memory_order_seq_cst) || stop.load(std::memory_order_acquire)) return;
            ++idle;
            if (deadline_active() && ((idle & 63u) == 1u) && (deadline_hit.load(std::memory_order_acquire) || deadline_timed_out()))
                return;
            if (idle < 1000) cpu_relax();
            else std::this_thread::yield();
        }
    }

    void worker_loop(unsigned worker) noexcept {
        const RealtimeThreadPriority priority;
        if (options.realtime_priority && !priority.raised()) priority_failures.fetch_add(1, std::memory_order_relaxed);
        const ScopedSubnormalGuard subnormal_guard;
        if (options.start_delay.count() > 0) {
            const auto until = std::chrono::steady_clock::now() + options.start_delay;
            while (!stop.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::uint64_t seen = 0;
        for (;;) {
            if (stop.load(std::memory_order_acquire)) return;
            const auto current = generation.load(std::memory_order_acquire);
            if (current == seen) {
                bool changed = false;
                const auto until = active_until_ns.load(std::memory_order_relaxed);
                if (options.spin_iterations && until != 0 && closed.load(std::memory_order_acquire) &&
                    worker < job_worker_limit.load(std::memory_order_acquire)) {
                    for (unsigned spin = 0; spin < options.spin_iterations; ++spin) {
                        if (stop.load(std::memory_order_acquire)) return;
                        if (generation.load(std::memory_order_acquire) != seen) {
                            changed = true;
                            break;
                        }
                        if ((spin & 63u) == 0u &&
                            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch()).count()) >= until)
                            break;
                        cpu_relax();
                    }
                }
                if (!changed) {
                    if (stop.load(std::memory_order_acquire)) return;
                    if (generation.load(std::memory_order_acquire) == seen)
                        generation.wait(seen, std::memory_order_acquire);
                }
                continue;
            }
            seen = current;
            if (worker >= job_worker_limit.load(std::memory_order_acquire)) continue;
            active.fetch_add(1, std::memory_order_seq_cst);
            if (closed.load(std::memory_order_seq_cst) || stop.load(std::memory_order_acquire)) {
                active.fetch_sub(1, std::memory_order_seq_cst);
                continue;
            }
            run_ready(worker, false);
            active.fetch_sub(1, std::memory_order_seq_cst);
        }
    }

    bool publish(const MixExecution& graph, std::span<const std::uint8_t> node_active, void* context,
                 RunNode function, std::chrono::steady_clock::time_point deadline) noexcept {
        const auto count = graph.nodes.size();
        if (node_active.size() != count || count > max_nodes) return false;
        for (std::size_t i = 0; i < count; ++i) active_flags[i] = node_active[i] ? 1 : 0;
        execution = &graph;
        job_context = context;
        run_node = function;
        job_deadline = deadline;
        deadline_hit.store(false, std::memory_order_relaxed);
        ready_head.store(sentinel, std::memory_order_relaxed);
        std::size_t active_count = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (!active_flags[i]) {
                remaining[i].store(0, std::memory_order_relaxed);
                continue;
            }
            ++active_count;
            std::uint32_t predecessors = 0;
            for (const auto p : graph.nodes[i].predecessors)
                if (p < count && active_flags[p]) ++predecessors;
            remaining[i].store(predecessors, std::memory_order_relaxed);
        }
        for (std::size_t i = 0; i < count; ++i)
            if (active_flags[i] && remaining[i].load(std::memory_order_relaxed) == 0)
                push_ready(static_cast<std::uint32_t>(i));
        completed.store(0, std::memory_order_relaxed);
        active_nodes.store(static_cast<std::uint32_t>(active_count), std::memory_order_relaxed);
        job_worker_limit.store(static_cast<unsigned>(std::min<std::size_t>(participants, std::max<std::size_t>(1, active_count))),
                               std::memory_order_relaxed);
        // Pair with the acquire generation load and the helper's active/closed check.
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const auto spin_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(options.active_spin).count();
        active_until_ns.store(now > 0 ? static_cast<std::uint64_t>(now) + static_cast<std::uint64_t>(std::max<std::int64_t>(0, spin_ns)) : 0,
                              std::memory_order_relaxed);
        closed.store(false, std::memory_order_seq_cst);
        generation.fetch_add(1, std::memory_order_seq_cst);
        generation.notify_all();
        return true;
    }

    void finish() noexcept {
        closed.store(true, std::memory_order_seq_cst);
        unsigned idle = 0;
        while (active.load(std::memory_order_seq_cst) != 0) {
            if (++idle < 1000) cpu_relax();
            else std::this_thread::yield();
        }
    }
};

MixPool::MixPool(MixPoolOptions options) : impl(std::make_unique<Impl>(options)) {}
MixPool::~MixPool() = default;

unsigned MixPool::workers() const noexcept { return impl->participants; }

void MixPool::request_stop() noexcept { impl->request_stop(); }

void MixPool::record_serial() noexcept { impl->serial.fetch_add(1, std::memory_order_relaxed); }

MixPoolStats MixPool::stats() const noexcept {
    return {impl->scheduled.load(std::memory_order_relaxed), impl->serial.load(std::memory_order_relaxed),
            impl->deadline_fallbacks.load(std::memory_order_relaxed), impl->helper_nodes.load(std::memory_order_relaxed),
            impl->caller_nodes.load(std::memory_order_relaxed), impl->priority_failures.load(std::memory_order_relaxed)};
}

bool MixPool::run(const MixExecution& execution, std::span<const std::uint8_t> active, void* context,
                  RunNode run_node, std::chrono::steady_clock::time_point deadline) noexcept {
    const ScopedSubnormalGuard subnormal_guard;
    if (!impl->publish(execution, active, context, run_node, deadline)) return false;
    impl->run_ready(0, true);
    impl->finish();
    impl->scheduled.fetch_add(1, std::memory_order_relaxed);
    return true;
}

} // namespace kj
