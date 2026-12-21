# ADR-049 | VST3 processing in a dedicated process

Status proposed for PLUGIN-002. Only the measurement and fault protocol are implemented in a verification build. The shipping desktop still follows [ADR-030](0030-automatic-plugin-discovery.md). [Windows evidence and reproduction](../verification/windows-vst3-isolation.md).

## Scope and ownership

Choose one process per active instance. A shared host can take down the mix. A class host can take down every track using the same compressor, including independent renders. The 32 instrument and 64 effect class limits constrain registrations, not simultaneous live, preview, editor, retiring and offline instances. Never spawn for the full discovery list. Measure aggregate admission separately from the [processor domain](0022-processor-lifecycle.md) reservation.

On Windows CI, a single child took 1.98–2.41 seconds to start and used 5.3–5.4 MiB private commit for the effect or 28.6–29.1 MiB for the instrument. Local Release starts took about 0.21–0.29 seconds in the initial run. Spawning on the message thread would visibly stall edits. Start and restore on preparation workers, run vendor owner phases on the child's message thread, and publish only prepared instances. Reclaim after hazard clearance off the callback. Require a global admission budget and overlapping graph measurements before enabling this in the workspace. Refuse excess work without a partial swap or an implicit in-process fallback.

Use the scanner's one-process, 768 MiB, kill-on-close Job Object and suspended launch. Give the child only the unnamed mapping and two request/reply event pairs through an explicit inheritance list. Check the actual parent PID, executable path, liveness, job membership and both endpoint IDs before loading. Pin and rehash the selected binary, verify class and digest, and retain the write-deny handle. The job bounds resources. It cannot stop hostile same-user code from using ordinary Windows privileges. Production admission must also move descriptor construction, preset capture and any vendor code in first-use validation out of KJ.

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

Double buffering saved parent time. It added a full period, 1.33–5.33 ms per serial stage. KJ splits at meter, tempo and upstream delay boundaries. Returning the previous call's buffer cannot give a constant delay across those splits. A fixed 256-frame FIFO would consume the entire instrument priming allowance before vendor latency. Preserve the 256-frame block and priming limits, vendor timing checks and [serial compensation](0031-serial-compensation-proposal.md). Revisit the FIFO if multi-instance timing fails.

The worst synchronous 64-frame effect took 1,315.5 µs against 1,333.3 µs. A single measured period per instance is unsafe for serial chains. The probe grants one period to one isolated device. Production must pass down one absolute callback deadline with headroom for mixing and publication, bound each spin by the remaining budget, and test deadline exhaustion across inserts and split blocks. No new latency or headroom is assumed in the engine today.

## Failure and recovery

The [v1 protocol](../../providers/vst3/isolation.hpp) uses fixed-size snapshots and sequence checks. The [consumer](../../providers/vst3/block_link.hpp) owns one outstanding synchronous request. Poll a stale slot once before reuse. Discard its audio, preserve timing invalidation and request a reset on resumption. A late live block produces silence and one underrun. Three consecutive misses latch hung. Child exit, invalid replies and I/O failure latch faulted immediately. Count a terminal transition once and stop touching IPC. Use independent owner supervision for idle exits and stalled controls in production. Preserve the last committed `DeviceState` even if capture fails. Uncommitted editor changes can be lost.

No automatic restarts. Withdraw and retire the failed lease. Explicit Restart creates a new mapping, rechecks identity and restores the last committed configuration. Failed recovery stays silent. Reopening must support bypassing a previously faulting device without deleting its slot. Expose a red fault LED, status and Restart in the workspace only together with the public operation.

Propose a versioned `hosting` record in `plugins.list`, `resources.tracks`, `routing.list` and live session status. Key by stable track or channel and slot, with instance generation, actual mode, starting/running/faulted/hung/restarting, bounded reason, cumulative faults and underruns. Publish snapshots off the callback. A separately authorized runtime restart must verify session, device identity and generation, accept no path or payload and be discoverable through MCP. No revision, dirty flag, undo step, redo invalidation or project format change. These reads and the operation remain PLUGIN-002 work.

## Editor, rendering and compatibility

Use a separate presentation child with a top-level window kept above KJ. Avoid cross-process reparenting, focus and DPI coupling. Keep the 30 Hz gesture service, one checkpoint on release, private replay checks, dirty and differs guards and the live effect monitor tap from [ADR-023](0023-vst3-instrument-admission.md) and [ADR-029](0029-processor-effects.md). Opening a window must never load vendor code silently in the parent. The probe only tests failure at editor creation.

Use fresh instances and ordered synchronous blocks for export, analysis, candidate and committed renders. The five-second per-block offline watchdog fails the job on timeout, with no silent substitution or retry. Propagate failure before publishing any file or result. The test composition checks a failure flag and exact fixture PCM16. Production job and export propagation remain open. No bit-exact promise for nondeterministic commercial devices.

Keep comparison in verification builds only. No shipping command-line downgrade, project switch or remote choice of host. Reconsider after measured compatibility failures and explicit security review.
