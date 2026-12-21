# ADR-049 | VST3 processing in a dedicated process

Status proposed for PLUGIN-002. Partially implemented in the Windows desktop through effect admission, retained processing and offline failure propagation. [ADR-030](0030-automatic-plugin-discovery.md) discovery remains in place. Instruments and original editors still execute in KJ. [Windows evidence and reproduction](../verification/windows-vst3-isolation.md).

## Scope and ownership

Choose one process per active instance. A shared host can take down the mix. A class host can take down every track using the same compressor, including independent renders. The 32 instrument and 64 effect class limits constrain registrations, not simultaneous live, preview, editor, retiring and offline instances. Never spawn for the full discovery list. Measure aggregate admission separately from the [processor domain](0022-processor-lifecycle.md) reservation.

On Windows CI, a single child took 1.98–2.41 seconds to start and used 5.3–5.4 MiB private commit for the effect or 28.6–29.1 MiB for the instrument. Local Release starts took about 0.21–0.29 seconds in the initial run. Spawning on the message thread would visibly stall edits. Start and restore on preparation workers, run vendor owner phases on the child's message thread, and publish only prepared instances. Reclaim after hazard clearance off the callback. The [effect channel](../../providers/vst3/effect_channel.hpp) reserves the full 768 MiB private commit ceiling per job. Eight concurrent reservations bound private commit to 6 GiB per desktop across admission, active, preview, offline and retiring effects. This conservative initial cap accommodates one maximum eight-slot chain, or two overlapping four-slot graphs. It excludes shared mappings, scanner and desktop memory. Measure larger graphs before raising it. First-use admission waits for worker completion on the initiating thread. A slow child can stall the interface until startup fails. Refuse excess work without a partial swap or an implicit in-process fallback.

Use the scanner's one-process, 768 MiB, kill-on-close Job Object and suspended launch. Give the child only the unnamed mapping and two request/reply event pairs through an explicit inheritance list. Check the actual parent PID, executable path, liveness, job membership and both endpoint IDs before loading. Pin and rehash the selected binary, verify class and digest, and retain the write-deny handle. The job bounds resources. It cannot stop hostile same-user code from using ordinary Windows privileges. Effect admission builds descriptors and captures a default preset in a disposable child. A fresh [processor](../../providers/vst3/effect_host.cpp) restores the pinned preset and sparse overrides for each active insert. The child owns activation, bounded automation, DSP, capture and teardown. The parent queues discontinuity clears before the next block.

## Transport decision

Choose synchronous exchange with a bounded wait, adding **zero frames** to `ProcessorTiming`. At 48 kHz on windows-2022 MSVC Debug the first controlled series gave these microseconds per block. Each cell covers 512 blocks. Pipeline completion includes dispatch through the child writing its result. Parent cost includes submitting the next block and collecting the previous one.

| Fixture | Frames | Synchronous round trip p50 / p99 | Pipeline completion p50 / p99 | Pipeline parent p99 | Misses sync / pipeline |
| --- | ---: | ---: | ---: | ---: | ---: |
| Effect | 64 | 42.3 / 112.6 | 37.9 / 102.6 | 24.0 | 0 / 0 |
| Effect | 128 | 54.7 / 105.0 | 44.2 / 95.7 | 21.4 | 0 / 0 |
| Effect | 256 | 77.3 / 163.3 | 59.9 / 127.3 | 37.5 | 0 / 0 |
| Instrument | 64 | 61.2 / 115.9 | 56.6 / 87.5 | 16.2 | 0 / 0 |
| Instrument | 128 | 80.2 / 142.2 | 68.3 / 136.1 | 25.0 | 0 / 0 |
| Instrument | 256 | 107.9 / 206.4 | 88.1 / 172.2 | 42.6 | 0 / 0 |

The [v2 repeat](../verification/windows-vst3-isolation.md#production-effect-checkpoint) on `b77cefb` measured synchronous FX p99 of 293.5 / 187.2 / 245.7 µs at 64 / 128 / 256 frames with no misses. Pipeline service p99 was 109.3 / 141.0 / 185.1 µs. Only the pipelined instrument missed, once each at 64 and 256. Synchronous FX startup reached 3.42 seconds. Keep first-use responsiveness and overlapping instance pressure as acceptance gates.

Double buffering saved parent time. It added a full period, 1.33–5.33 ms per serial stage. KJ splits at meter, tempo and upstream delay boundaries. Returning the previous call's buffer cannot give a constant delay across those splits. A fixed 256-frame FIFO would consume the entire instrument priming allowance before vendor latency. Preserve the 256-frame block and priming limits, vendor timing checks and [serial compensation](0031-serial-compensation-proposal.md). Revisit the FIFO if multi-instance timing fails.

The worst synchronous 64-frame effect took 1,315.5 µs against 1,333.3 µs. A single measured period per instance is unsafe for serial chains. The probe grants one period to one isolated device. The hardware callback timestamps entry once. Every stage and segment shares the same absolute deadline at 75% of the period via `MixScratch` and `ProcessorContext`. This reserves the last quarter for other work as a policy, without guaranteeing that mixing or the OS will meet it. Once exhausted, later stages skip IPC, silence their output and request reset without blaming the child for a hang. Test delay arrival, tempo and meter splits separately from driver timing. Instrument priming stays at 256 frames, while total path delay remains bounded at 65,536 frames under ADR-031.

## Failure and recovery

The [v2 protocol](../../providers/vst3/isolation.hpp) uses fixed-size snapshots and sequence checks. The [consumer](../../providers/vst3/block_link.hpp) owns one outstanding synchronous request. Poll a stale slot once before reuse. Discard its audio, preserve timing invalidation and request a reset on resumption. A child outage produces silence and one underrun until valid audio resumes. Three missed callbacks latch hung. Sub-blocks sharing a deadline cannot multiply misses. A downstream stage skipped because the budget was exhausted counts one underrun per skipped callback. Child exit, invalid replies and I/O failure latch faulted immediately. Count a terminal transition once and stop touching IPC. Use independent owner supervision for idle exits and stalled controls in production. Preserve the last committed `DeviceState` even if capture fails. Uncommitted editor changes can be lost.

The link never retries a terminal failure. A failed lease stays silent until the graph retires it. A later structural rebuild can create a new lease. Before acceptance, retain the fault by stable identity across rebuilds, supervise idle exits and retire failed children promptly without automatic restart. Explicit Restart creates a new mapping, rechecks identity and restores the last committed configuration. Failed recovery stays silent. Reopening must support bypassing a previously faulting device without deleting its slot. Expose a red fault LED, status and Restart in the workspace only together with the public operation.

Propose a versioned `hosting` record in `plugins.list`, `resources.tracks`, `routing.list` and live session status. Key by stable track or channel and slot, with instance generation, actual mode, starting/running/faulted/hung/restarting, bounded reason, cumulative faults and underruns. Publish snapshots off the callback. A separately authorized runtime restart must verify session, device identity and generation, accept no path or payload and be discoverable through MCP. No revision, dirty flag, undo step, redo invalidation or project format change. These reads and the operation remain PLUGIN-002 work.

## Editor, rendering and compatibility

The current presentation and monitor instances still run in KJ and can end a session. The proposed editor design uses a separate presentation child with a top-level window kept above KJ. Avoid cross-process reparenting, focus and DPI coupling. Keep the 30 Hz gesture service, one checkpoint on release, private replay checks, dirty and differs guards and the live effect monitor tap from [ADR-023](0023-vst3-instrument-admission.md) and [ADR-029](0029-processor-effects.md). Opening a window must never load vendor code silently in the parent. The probe only tests failure at editor creation.

Use fresh instances and ordered synchronous blocks for export, analysis, candidate and committed renders. The five-second per-block offline watchdog fails the job on timeout, with no silent substitution or retry. Propagate failure before publishing any file or result. The production render loop checks `processing_failed()` after mixing and before each sink call, including preroll. Fixture tests compare PCM16 WAV bytes and check that a crash or stall publishes no output. Dedicated job-level fault tests remain open. No bit-exact promise for nondeterministic commercial devices.

Keep comparison in verification builds only. No shipping command-line downgrade, project switch or remote choice of host. Reconsider after measured compatibility failures and explicit security review.
