# ADR-031 | Proposed serial compensation and transport epochs

Status accepted by the owner on December 19, 2026 for phased implementation. Phase 1 is implemented as described in [Phase 1](#phase-1-implementation). Extends [processor lifecycle](0022-processor-lifecycle.md) and [processor effects](0029-processor-effects.md).

## Why a new contract is required

At e76c0cc [Transport](../../modules/ui/transport/Transport.hpp) renders at the published cursor, wraps inside a callback and can reuse a schedule across routing changes. A stale block can consume DSP before cursor publication fails. [Effect lanes](../../modules/audio/processor_track.hpp) detect only frame inequality. A restart at the expected frame escapes that test. The [adapter](../../providers/vst3/host.cpp) releases held notes on reset. JUCE 8.0.13 juce_VST3PluginFormatImpl.h reset() takes processMutex and cycles setProcessing and setActive. It cannot safely run there. A delay ring alone leaves leading silence, drops the last delayed samples and preserves stale reverb. Unbounded callback pre-roll and sharing a running instance with a priming worker are excluded.

## Proposed serial plan

Compile immutable timing per active edge from the same revision, rate, provider metadata and topology as the mix. Use checked 64-bit frames. Keep retained instrument priming (at most 256 frames) exactly once. Native notes, primed instruments and regions enter their track at residual delay zero. Sum active insert delays per chain. Bypass and unavailable pass-through add zero. For every group take the maximum track chain delay over both main and post-fader send inputs. Delay each edge independently by the difference before summing. Add group chain delay. Repeat at master with direct tracks and groups, then add master chain delay to obtain D. For example a 19-frame track sent to a group also fed by a 31-frame track needs 12 on that send. With a 7-frame group chain its direct edge needs 19. A 5-frame master makes D = 43.

Reject D above 65,536 frames or summed edge lengths above 2,097,152 stereo float frames (16 MiB per graph plus descriptors). Allocate and zero rings before publication. Charge simultaneous active, pending and retiring graphs against a 48 MiB live ring pool and reserve processor slots before preparing. ProcessorDomain has 128 slots, so two maximal 80-lane graphs cannot coexist. Return an explicit capacity error without a partial swap. Account offline memory separately under job admission. Run silent edges until drained, including muted native tracks with retained inserts. Preserve existing summation and skip all delay work when D is zero.

## Presentation and discontinuities

Use a generation distinct from musical revision for play, seek, restart, loop wrap, rate/device change and structural or bypass replacement. Continuous blocks and timing-invariant scalar changes keep state. Stop invalidates pending work. A worker prepares exclusive fresh leases through ProcessorDomain with owner-affine lifecycle, and feeds the graph from target T for D frames without presenting them. At presentation T process input T+D. Offset each stage's musical context by its upstream delay, splitting at tempo boundaries. Advance the displayed cursor only for presented samples. Hardware buffering is additional device latency. Seek starts with empty history at T. No invented sustained notes. No project edits.

Publish only matching epochs at block boundaries. While pending hold the cursor and output explicitly indicated silence. Prime one independent loop-start epoch in advance. If unavailable at wrap, pause at the boundary and report pending or unsupported capacity. Never reuse stale DSP. Retire after callback release. No claim of click-free switching. Add a bounded processor timing-invalid signal and a result path from the currently void mixer. On timing change suppress the affected block, stop with an unsupported timing diagnostic and invalidate the epoch. Abort offline publication. Show pending, failure, missing provider, reported delay and applied edge delays via existing status and FX details.

## Render and tails

Candidate and committed jobs own disjoint graphs. Warm from zero for offline range history. For [A,B) consume [0,B+D), discard A+D and emit exactly B-A. For full songs extend the source end including instrument releases by the maximum path sum of active effect tails, capped at ten seconds total. Sum serial tails and take maxima at fan-in. Unknown or infinite tails consume the cap. Flag truncation and preserve the original timing classification in the adapter. Feed silence after sources end. Drain D separately outside the audible tail budget. Check cancellation every block including priming, charge all work to admission and reject excess before opening output.

## Promotion gates

First prove epoch handoff, invalidation, admission failure, owner-affine retirement and loop starvation with deterministic fakes. Then compare stereo impulses and inverted correlated signals at block edges through native, retained and region paths, cascades, direct plus grouped sends and master. Require exact fixed-delay nulls across block sizes including final samples, no old tail on restart, dynamic timing rejection, candidate isolation, persistence and unchanged zero-delay hashes. Repeat controlled Windows VST3 and commercial checks. Reconsider the budget after measured deadline and memory results.

## Phase 1 implementation

Implemented on `claude/project-thread-olyh7a` with [compensation tests](../../tests/unit/compensation.cpp) and a [transport fake](../../tests/desktop/CompensationVerification.cpp).

- [prepare_mix](../../modules/audio/playback.cpp) computes the serial plan above from the active effect lanes of the prepared schedule and allocates one zeroed stereo `DelayLine` per delayed track main edge, post-fader send and group edge. D is `MixPlan::latency`. The 65,536-frame and 2,097,152-frame bounds reject the mix with a limit error. With D zero nothing is allocated and the existing summation runs unchanged, so zero-delay hashes are preserved. Delays apply after channel gain. Channels with a delayed edge run every block so their lines advance, including muted native tracks.
- `mix_stereo` at frame F presents the arrangement at F - D and drains until `plan.frames + D`. Offline renders consume `[0, B + D)`, discard `A + D` and emit exactly `B - A`. Render and export results report `compensationFrames`.
- Delay-line reset is constant time: a line outputs silence until refilled, so history is never replayed and the callback never clears memory.
- `RetainedProcessor::clear()` is a new optional contract that discards DSP history. `ProcessorAffinity::clear` routes it to the host owner. The VST3 adapter implements it with JUCE `reset()`, which cycles `setProcessing` and `setActive` under the process lock, on the owner only.
- [Transport](../../modules/ui/transport/Transport.hpp) starts a new epoch on play, seek, stop and restart, schedule replacement and a changed compensation layout. It resets every delay line and marks lanes for reset. If any lane needs an owner clear, the callback publishes a request, outputs explicitly silent blocks, does not process any lane and holds the cursor until the message thread acknowledges. The owner clears only a plan it still owns. The callback then processes from T for D frames without presenting them and advances the cursor only for presented samples. Scalar mix edits on the same schedule and layout share the running delay state.
- `transport.status` reports `latencyFrames` and `compensation` (`idle`, `presenting`, `clearing`, `warming`). `transport.latency` and MCP `kj_transport_latency` report D, insert latencies, chain sums and every applied edge delay.

Phase 1 deviations, to be closed in later phases:

- Warm-up runs in the callback at the normal block rate instead of a worker preparing fresh leases. It processes no more than one device block per callback, so it is bounded, but the first D frames after each epoch are silent.
- The owner clear waits for the 30 Hz desktop timer, so an epoch with hosted plug-ins starts up to about one timer period later.
- A pattern loop wraps continuously: delay lines and plug-in state carry across the wrap, so the presented stream is the looped sources delayed by D. No independent loop-start epoch is primed.
- Musical context passed to each stage is not yet offset by its upstream delay.
- Closed in phase 2: tails now sum along serial chains and take the maximum at each group and master fan-in, capped at ten seconds in total. Unknown or infinite tails consume the cap and set `effect_tail_truncated`. Renders report `effectTailFrames` and `effectTailTruncated`.
- No timing-invalid signal from processors yet. A latency change still requires replacement through existing metadata checks.
- Capacity is checked per mix. A shared 48 MiB pool across active, pending and retiring graphs is not enforced.
