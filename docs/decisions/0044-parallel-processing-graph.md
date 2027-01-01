# ADR-044 | Dependency-aware parallel processing graph

Status: proposed for ENGINE-001. Phase 1 (graph derivation and offline serial measurement without parallelism) is implemented. The phase 2 scheduler decision is [ADR-150](0150-dependent-mix-scheduler.md), which supersedes the scheduler options and recommendation below. Builds on [processing graph](../specifications/10-processing-graph.md), [audio engine](../specifications/09-audio-engine.md), [ADR-024](0024-serial-routing.md) and [ADR-031](0031-serial-compensation-proposal.md).

**Context.** KJ currently executes the prepared stereo mix serially in `mix_stereo` (`modules/audio/playback.cpp`): active tracks, track insert chains, group buses, group insert chains, master inserts and master gain run sequentially on one thread. Before committing to a parallel audio scheduler, KJ needs a concrete DAG representation of the prepared mix and serial per-node timings so the theoretical speed-up (`total_node_time / critical_path_time`) is measured per fixture rather than guessed.

**Decision (Phase 1 — measurement only).**

- **Graph as data (`modules/audio/include/kj/mix_graph.hpp`, `modules/audio/mix_graph.cpp`).** `build_mix_graph(project, plan, mix)` derives a deterministic DAG from the prepared mix with nodes for active tracks, active (non-bypassed) inserts on tracks/groups/master, groups and master, and directed edges (`insert`, `main`, `send`) carrying compensation delays. Nodes are ordered topologically (`from < to`) with 0-based static levels and a critical path by node count. `kj-headless graph PROJECT` emits the graph as JSON.
- **Offline serial benchmark.** `benchmark_mix` and `kj-headless bench PROJECT` render the project serially through `mix_stereo_profiled` (a compile-time-specialized instantiation of the exact same `mix_stereo` loop, leaving live `mix_stereo` unchanged with zero profiling overhead) and report per-node processing time, time-weighted critical path and theoretical speed-up. Sample-by-sample parity against `render_production_signal` is tested across fixtures.

**Scheduler options for Phase 2 (for evaluation, not yet implemented).**

| Option | Execution model | Pros | Risks / trade-offs |
| --- | --- | --- | --- |
| **A. Static topological levels (wave barriers)** | Partition nodes into static levels `0 .. level_count - 1` computed at plan preparation. Each level dispatches its independent nodes across a fixed worker pool and synchronizes once at a barrier before the next level. | Simple, zero dynamic queue contention, trivial to prove deadlock-free, fits shallow ROUTE-001 graphs (2–6 levels) cleanly. | Stragglers stall the whole level: if track 1 has 4 inserts and track 2 has 0, track 2 finishes early while track 1's insert chain blocks every group bus at level 2+. |
| **B. Dependency-driven work stealing (in-degree countdown)** | Precompile adjacency lists and initial predecessor counts into the immutable plan. When a node finishes, it decrements each successor's atomic counter (`fetch_sub`) and pushes ready successors onto its local bounded lock-free deque; idle workers steal from peer deques. | Exploits fine-grained overlap across unequal chain lengths (e.g. a ready group bus runs while an unrelated heavy track chain finishes) and generalizes cleanly to nested groups and sidechains. | Higher per-node synchronization overhead (atomic counters + deque ops); for small graphs (2–5 cheap native tracks), scheduling overhead can exceed serial execution unless gated by a minimum work/node threshold. |

**Recommendation for Phase 2.** Start with a hybrid/cost-gated prototype comparing Option A and Option B on `kj-headless bench` fixtures (from 2-track native projects up to 36-track routed sessions with VST3 inserts), keeping single-thread serial execution whenever `theoretical_speedup < 1.3` or `total_node_micros` is below the dispatch break-even threshold.

*Phase 2 update.* Both options were measured; [ADR-150](0150-dependent-mix-scheduler.md) records the ready-node implementation, removes static levels and replaces the cost model with a measured four-active-track threshold, a fixed pool, a bounded deadline rule and opt-in live playback.

**Real-time constraints (mandatory for Phase 2).**

- **Zero allocation and zero blocking locks on the audio thread.** All node output buffers, atomic dependency counters, ready deques and worker task descriptors are preallocated during off-thread plan preparation and owned by the immutable published plan. No `malloc`, `std::mutex`, `std::condition_variable::wait` or logging in the audio callback.
- **Deterministic fan-in summation.** Floating-point addition is non-associative. Each summing node (group bus or master) reads its predecessors' preallocated stereo output buffers in fixed canonical order (track index, then group index) after all predecessors complete, guaranteeing bit-for-bit parity with the serial reference.
- **Bounded worker wakeup and deadline fallback.** Workers belong to a fixed real-time-priority pool created outside the callback and signaled with lock-free atomics/semaphores (futex/Win32 event). The audio callback itself participates as worker 0 and executes remaining ready nodes directly if workers wake late, bounding tail latency without blocking on a lock.
- **Plan lifecycle and safety.** Graph plans publish atomically at block boundaries and retire through epoch-based reclamation off the callback thread. Retained processors remain single-threaded per instance (exclusive ownership per node, matching [ADR-022](0022-processor-lifecycle.md)). Live-monitored paths are never anticipatively pre-rendered.

**Acceptance metrics for Phase 2.**

1. **Sample parity:** Bit-exact equality (0 PCM16 diff; deterministic fan-in order) against the serial `mix_stereo` reference on all deterministic fixtures and routed stress tests.
2. **Real-time safety:** Zero heap allocations and zero lock acquisitions on the audio thread across debug, ASan/UBSan and real-time-audit runs.
3. **Speed-up and efficiency:** Measured parallel wall time achieves `>= 50%` of `theoretical_speedup` on multi-track sessions with `theoretical_speedup >= 2.0`, and never regresses single-track or light sessions by more than `5%` (enforced by the serial fast-path threshold).
4. **Callback deadline headroom:** Measured p50, p99 and max block time at 48 kHz / 128 frames (2.67 ms nominal deadline) improve over the serial baseline with zero added deadline misses or underruns on sustained device runs.

**Alternatives.** Implementing a parallel scheduler immediately without per-node measurement was rejected: shallow native fixtures may be memory-bandwidth or dispatch-bound, and measuring critical paths first prevents premature complexity.

**Consequences.** Phase 1 adds zero runtime overhead to live playback and introduces `kj-headless graph` and `kj-headless bench` for reproducible per-fixture baselines. Phase 2 must benchmark against Phase 1's serial reference before enabling parallel execution.

**Reconsider** when nested group-to-group routing, sidechains or feedback delay boundaries expand the DAG beyond the ROUTE-001 topology.
