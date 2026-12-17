# What must survive a routing change?

- ID: playback
- Category: system
- Scope: Live scheduling, ownership and the direct stereo path
- Reviewed: 66e72f275ca6f628cd2716549a686a475f75fb3f
- Implementation: partial
- Evidence: [Lifecycle probes](../verification/windows-processor-lifecycle.md) cover owner affinity, dense replacement and closure.
- Sources: [Mixer kernel](../../modules/audio/playback.cpp), [Transport](../../modules/ui/transport/Transport.hpp), [ADR-022](../decisions/0022-processor-lifecycle.md)
- Related: [Providers](providers.md) · [Rendering](render.md) · [Editor](instruments.md)
- Limits: General routing and broad device endurance remain open.
- Open: How will solo reachability and post-fader sends interact with bypass and muted tails?
- Currency: current

## Explanation

The serial path accumulates native mono voices and retained stereo lanes through track scratch, ramps and the master sum. Silence at the output does not imply zero work. A muted retained instrument still consumes events and advances state. Skipping it like a silent native voice can replay stale sound on unmute.

### Who owns the running instance?

A schedule holds leases. Scalar mixer publications can share that schedule. Structural replacements prepare separately. Respect independent construction and activation affinity, worker cancellation and the current device generation. Protect callback reads before retiring old publications. Reclaim and release on the designated side after use. Never wait, allocate, dispatch or drop the last owner on the callback. Audition and offline work have their own instances. See [lifecycle](../engineering/processor-lifecycle.md).

### Routing review

The [graph contract](../specifications/10-processing-graph.md) separates today's direct path from proposed edges. For the [next slice](../agents/handoff.md) keep the no-route path sample-identical. Validate stable destinations, cycles, fan-out and tail budgets before publication. Preallocate group buffers in dependency order. A scalar bus change should preserve leases. A topology change must never inherit an editor acknowledgement just because a track ID matches. Compare live, candidate and export on mixed native and retained input, including silence after note-off.
