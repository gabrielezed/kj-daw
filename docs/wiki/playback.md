# What must survive a routing change?

- ID: playback
- Category: system
- Scope: Live scheduling, ownership and the direct stereo path
- Reviewed: e76c0cc38ed033eb5be71890da3372f1bc02939f
- Implementation: partial
- Evidence: [Lifecycle probes](../verification/windows-processor-lifecycle.md) cover owner affinity, dense replacement and closure. [Routing checks](../verification/windows-routing.md) cover the serial subset.
- Sources: [Mixer kernel](../../modules/audio/playback.cpp), [Transport](../../modules/ui/transport/Transport.hpp), [ADR-022](../decisions/0022-processor-lifecycle.md)
- Related: [Providers](providers.md) · [Rendering](render.md) · [Editor](instruments.md)
- Limits: General routing and broad device endurance remain open.
- Open: What transition policy should cover structural changes and future effect tails?
- Currency: current

## Explanation

The serial path accumulates native mono voices and retained stereo lanes through track scratch, ramps and the master sum. Silence at the output does not imply zero work. A muted retained instrument still consumes events and advances state. Skipping it like a silent native voice can replay stale sound on unmute.

### Who owns the running instance?

A schedule holds leases. Scalar mixer publications can share that schedule. Structural replacements prepare separately. Respect independent construction and activation affinity, worker cancellation and the current device generation. Protect callback reads before retiring old publications. Reclaim and release on the designated side after use. Never wait, allocate, dispatch or drop the last owner on the callback. Audition and offline work have their own instances. See [lifecycle](../engineering/processor-lifecycle.md). Processor effect inserts lease one lane each in the same schedule, run in chain order with kernels and extend the plan by a tail of at most 10 seconds ([ADR-029](../decisions/0029-processor-effects.md)).

The [serial implementation](../../modules/audio/playback.cpp) duplicates native mono before inserts and retains stereo balance for processor lanes. Mute and solo gate the track and all its sends together, before and after the fader ([ADR-076](../decisions/0076-several-sends-per-track.md)). One main edge and one send can feed the same group. Groups process ordered inserts, gain and peak taps before master. Replacing the prepared mix preserves compatible instrument leases. The master chain runs after summing and before master gain. [Effect lanes](../../modules/audio/processor_track.hpp) report latency that `prepare_mix` compensates per mix edge under [ADR-031](../decisions/0031-serial-compensation-proposal.md). Instrument priming already handles up to one block. Play, seek and structural changes start a transport epoch that clears hosted plug-in history on the owner thread and warms up D frames before presenting.

Production mixes mono or stereo media before inserts at native duration. Pattern preview excludes arrangement media. See [track lanes](../decisions/0025-track-lanes.md) and [Windows checks](../verification/windows-workspace.md).
