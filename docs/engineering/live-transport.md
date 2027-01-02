# Authorized live transport

On Windows the arrangement ruler, Space, Play/Pause, Stop, live IPC and MCP control the same workspace transport. Requests execute on the desktop control thread. The callback consumes prepared playback plans and publishes state without accessing the project or IPC.

[MIDI recording](../decisions/0106-midi-recording.md) shares the transport recording states and optional count-in with audio. Only the musician starts a take. The MIDI origin is the punch tick and frames count the compensated performance. The temporary notes become readable as project data when the batch commits. The metronome also follows a pattern loop.

## Permission and lifecycle

Legacy `session.request` still offers **Read Only** and **Read and Edit**. For exact capabilities use `session.request-scopes "<client label>" <comma-separated-scopes>`. The new dialog lists each requested capability and lets the musician approve that list or deny it. `project.write` requires `project.read` and `transport.control` requires `transport.read`. `device.read` is independent. A runtime-only grant can read `session.permissions` and runtime discovery. Project names, notes, selection and history require project scope. MIDI port identifiers and names require `device.read` for enumeration. Saved input routing belongs to project reads and edits. Only the musician can enable a port.

The grant is tied to the open document. Revocation and expiry deny future operations. Playback already underway continues until the musician stops it, it reaches the end, or a device or document transition stops it. Local GUI controls always retain authority. Project replacement stops playback, resets the playhead to zero and rotates session identity. A device stop pauses active playback at the last accepted position. Restart enables a fresh explicit Play and does not resume automatically.

## Methods

All methods use the [live v1 envelope](live-protocol.md) and exact session ID. `session.hello` advertises `runtimeVersion: 1`. `runtime.discover` reports the methods, parameter schemas and granted scopes for any authorized client. The native MCP worker requires typed method schema 1 and rejects an incompatible hello with `version` before requesting consent.

| Live method | Fields | Scope | Result or effect |
| --- | --- | --- | --- |
| `session.permissions` | None | Any valid grant | Session, API/runtime versions and granted scope names. |
| `runtime.discover` | None | Any valid grant | Runtime version and method descriptors. |
| `transport.status` | None | `transport.read` | Current transport snapshot. `recording` holds `state` (`idle`, `preparing`, `recording`, `finishing`), `originTicks`, `frames`, `metronome`, `countIn`, `mode` (`free`, `punch`, `loop`), the range of a running punch or loop in `startTicks` and `endTicks`, and `pass`, which counts the passes of a loop from 1. Seek and loops answer `recording` during a take, while pause and stop end it. `multicore` holds the read-only scheduler state: `enabled`, `workers`, `scheduledBlocks`, `serialBlocks`, `deadlineFallbacks`, `deadlineMisses`, `helperNodes`, `callerNodes` and `priorityFailures` ([ADR-150](../decisions/0150-dependent-mix-scheduler.md)). |
| `transport.meters` | `revision offset limit` | `transport.read` and `project.read` | Page of track peaks, master peak and clipping at the observed transport generation. |
| `transport.latency` | None | `transport.read` and `project.read` | Plug-in delay compensation of the published plan: `latencyFrames` (D), `maximumFrames`, `sampleRateHz`, `state`, `historyClears`, `timingChanges` (latency changes reported by running plug-ins, each of which stopped playback and rebuilt the compensation), `poolBytes` and `poolCapacityBytes` (delay ring memory of all live graphs against the shared 48 MiB budget), master input and chain frames, per-track `inputFrames` (the longest delay among its children), `chainFrames`, `outputDelayFrames` and `sends` with the `delayFrames` of each send ID (`sendDelayFrames` repeats the first), per-group `inputFrames`, `chainFrames` and `outputDelayFrames`, and per-insert `latencyFrames`. Frame counts are decimal strings. `available` is false without a ready plan. |
| `midi.inputs` | None | `device.read` | Version 1 with `inputs` containing id, name, connected, enabled, opened and active. Disconnected enabled devices remain listed. |
| `midi.outputs` | None | `device.read` | Version 1 with `outputs` containing id, name, connected, enabled, opened, active, offsetMs and boolean clock. Keep identifiers and names private. Only the musician changes activation, offset and Send clock. |
| `device.status` | None | `device.read` | Actual active output state, readiness, sample rate in Hz, block size in frames, output channel count and sanitized error. Also `inputChannels` (0 until the musician uses an input), `monitoring`, `roundTrip` with `frames`, `offsetFrames` and `source`, `reported` or `measured`, and the read-only `multicore` object. |
| `transport.play` | None | `transport.control` | Starts or resumes. Rewinds from the end. Already playing is a no-op. |
| `transport.pause` | None | `transport.control` | Keeps the accepted position. Already inactive is a no-op. |
| `transport.stop` | None | `transport.control` | Stops and seeks to zero. Already stopped at zero is a no-op. |
| `transport.seek` | Integer `positionTicks` | `transport.control` | Seeks within the inclusive project extent, preserving activity except at the end. An ended transport becomes paused when repositioned. |

Successful playback controls return `accepted`, `changed` and a `transport` snapshot. Acceptance confirms control-thread execution. Use status to observe progress. Queries do not open a device, play sound or change the project. Unauthorized calls return `permission` or the normal session/grant error. Out-of-extent seeks return `invalid`. Playback from an empty project returns `empty` without attempting to open a device. Device and plan failures return `device` and `plan`. An active device can have no playable plan, and a clip extent containing no notes can play silence.

The snapshot contains `session`, exact decimal-string musical `revision`, `state` (`stopped`, `playing`, `paused`, `ended`), decimal-string `generation`, `positionTicks`, `positionSource` (`requested` or `processed`), integrated `elapsedMillis`, `ticksPerQuarter`, `extentTicks`, `planAvailable` and a nullable error. `milliBpm` is the effective tempo at the accepted tick and aliases `effectiveMilliBpm`. While a pattern loops, `milliBpm`, `elapsedMillis` and `musicalPosition` follow the one tempo and meter of the loop, and `loopTempoSource` tells where they come from: `playhead`, `placement` (the first use), `initial` or `chosen` ([ADR-087](../decisions/0087-pattern-loop-tempo.md)). It is null otherwise. `initialMilliBpm` is the tempo at zero and `variableTempo` indicates a map with additional points. `musicalPosition` provides bar, beat, tick within beat, bar interval and active signature. The generation is a wrapping 31-bit equality marker for control and plan changes. Natural progression and end are callback observations. Processed position is measured before device latency. Seek, pause and stop never change musical revision, allocator, dirty state, undo, redo or files.

Publishing a new occurrence schedule preserves the accepted musical tick and marks it as requested until the new callback generation processes it. Mixer-only edits reuse the schedule and preserve the accepted frame under the new generation. An edit that keeps an instrument with `in_place_changes` and the timing continues without a new generation, so its notes keep sounding ([ADR-065](../decisions/0065-instruments-edited-in-place.md)). Seek, undo, redo, restart and replacement follow the [timing handoff contract](timing-maps.md#runtime-and-external-access).

Device status reports `state` (`uninitialized`, `inactive`, `active`, `failed`), `available` (an open output), `sampleRateHz`, `blockFrames`, `outputChannels`, `playbackReady`, `multicore` and `error`. Inactive dimensions are zero. No query probes other hardware. Transport, device and meter status expose the same read-only `multicore` object: `enabled`, the active `workers` (0 when off), `scheduledBlocks` and `serialBlocks` live mix blocks, `deadlineFallbacks`, `deadlineMisses` (callbacks over the nominal period), `helperNodes`, `callerNodes` and `priorityFailures`. The setting itself belongs to the musician under Settings > Audio; no live or MCP method changes it.

Runtime side effects use a request sequence separate from musical writes. Per grant, the latest exact request ID and payload can return its retained receipt. Reusing the ID with different content or submitting an older ID returns `duplicate_request`. Reads do not consume this sequence. A cancellation observed before desktop admission removes the request. An admitted operation can finish despite a lost reply. The MCP adapter returns `runtime_uncertain` for uncertain delivery and never resends automatically. Observe the transport before deciding on a new operation.

## Device hosting v1

The hello and discovery metadata advertise `hostingVersion: 1`. With `project.read` the current `session.describe`, `resources.tracks`, `routing.list` and `plugins.list` replies carry that flag and a top-level `hosting` array. It covers the live schedule independently of page boundaries. Historical snapshots never borrow current health. Read again even at the same revision. A bypassed or inactive insert has no running instance. The array excludes offline processors, transient auditions and editor windows. Windows VST3 and CLAP processors report `isolated`. See the independent editor read below.

| Field | Meaning |
| --- | --- |
| `channelId`, `slotId`, `type` | Decimal-string track, group or master (`"0"`) and slot, plus the stable device type. Slot `"0"` means the retained track instrument. |
| `generation` | Decimal-string instance token scoped to the current session. Compare for equality, never infer from the musical revision. |
| `mode`, `state` | Processing mode `isolated` or `in-process`. States are `starting`, `running`, `faulted`, `hung` and `restarting`. |
| `reason`, `faults`, `underruns` | Empty or bounded host diagnostic without paths, and decimal-string counters for this slot lifetime. One continuous outage counts once. |
| `restartable` | The current slot is failed and eligible for a new attempt. Caller permissions still apply. |
| `loadPercent`, `worstLoadPercent` | CPU load as in `loads` of `transport.meters`, which also covers the devices that are not in this list. Null while the device is silent or not measured yet ([ADR-103](../decisions/0103-cpu-load-of-devices.md)). |

The `api.discover-routing` live method table includes `transport.restart-effect channelId slotId "type" generation` for inserts and `transport.restart-instrument channelId "type" generation` for track instruments. The latter addresses slot zero implicitly. The grant needs `project.read`, `transport.read` and `transport.control`. The normal session and ticket checks precede identity checks. Supplying another type, a stale generation, a bypassed slot, a healthy instance or a busy host fails with `conflict`. Extra arguments and bodies are rejected. Only one restart prepares at once. The result carries `accepted`, `session`, `revision` and hosting records. Acceptance starts work. Poll until the generation changes and verify `running`. On an uncertain reply observe before acting. A failed attempt remains silent. No project revision, dirty flag, history or file changes. The same operations drive the FX row and Track Instrument panel. The MCP worker groups both methods under `kj_transport_control`.

## Editor windows v1

The hello and discovery responses advertise `editorVersion: 1`. With `project.read`, current `session.describe`, `plugins.list`, `resources.tracks` and `routing.list` include that version and an `editors` array independent of paging. Historical replies omit runtime state. Each entry contains decimal strings `channelId` and `slotId` (slot zero for instruments), device `type`, `state` (`opening`, `open`, `not responding` or `failed`), a fixed English `reason` under 64 bytes and boolean `pending`. Failed rows remain visible for manual reopen. Read again after a conflict even when revision is unchanged.

A fresh comparison before render, history, replacement or a same-device mutation can detect an otherwise silent change. A timeout returns `conflict`. Wait for recovery or ask the musician to apply or explicitly discard. Window controls cannot be invoked remotely. No processor generation, project revision or history entry belongs to a window.

## Interactive playtest

Launch the candidate, open a copy of a project with MIDI clips, such as `tests/fixtures/evening-desktop.kj`, select one of the populated clips and enable **Session → Enable Local Access**. Use the existing [Codex configuration](mcp.md). Have the client request `project.read,transport.read,transport.control` and add `device.read` only if you want device status. Review the list in KJ, then select **Allow**.

> Inspect the selected MIDI clip and its arrangement placement. Seek to its beginning and start playback if the transport grant permits it. Report the observed position and pause when I ask. Keep the musical project intact.

Press Space to pause external playback. Click the ruler and ask the agent to read the new position. Verify Stop returns to zero. Revoke access and verify that the agent's next control is rejected.

> Propose a rhythmic variation in a separate clip. Preview it, wait for me to authorize the commit, and then play the variation.

The editing workflow also needs `project.write`. Runtime status describes position and output setup. It makes no claim about how the mix sounds.

## Next increment

API-004 can render an immutable, revision-pinned snapshot into a bounded temporary result and compute signal statistics without a project path. Gate rendering and analysis separately. Semantic musical structure analysis uses project data and a different contract from audio statistics. Audible preview and live transport also have separate lifecycles. PERSIST-001 remains a dependency for durable export/recovery that needs crash-safe file publication, while bounded in-memory render and analysis can progress independently. Export still needs destination-specific file authority. API-005 continues to own bounded subscription delivery.

## Retained playback

An accepted Play or pattern loop can be pending. Repeated Play keeps one intent. Seek changes its start. Pause and Stop cancel it even from rest. Pattern changes replace the context. Replacement of the document, device restart, preparation failure and revocation of the initiating grant invalidate pending intent. A cached receipt never executes again. A valid completion starts once. Explicit Play can retry a failure. No intent changes history.

Status also reports `latencyFrames`, the compensated plug-in delay D of the published mix, and `compensation`: `idle`, `presenting`, `clearing` (the callback is silent and holds the cursor while the desktop clears hosted plug-in history after play, seek or a structural change) or `warming` (the first D frames are processed but not presented). The processed position is the presented position. See [ADR-031](../decisions/0031-serial-compensation-proposal.md).

Use preparation (device-not-opened, device-unavailable, preparing, failed, unavailable, ready or empty), pendingPlay, requestedGeneration, activeGeneration, activeRevision and deviceGeneration alongside pattern, loop, cursor and planAvailable. KJ opens the audio device on the first play or audition: `device-not-opened` means no attempt was made in this session, and `device-unavailable` means an attempt found no working output or the device was lost. Active identifies the published plan, which can still serve older audio during replacement. It cannot certify physical audibility. Read the committed revision independently.

Audition restores a separate instrument into a short stereo schedule with a 320-tick note and room for note-off. Preview is capped at two seconds and can overlay arrangement or pattern playback. Latest preview wins. Stop, source change, restart and close invalidate it. See [hazards and stale blocks](processor-lifecycle.md).

For instruments and effects, `editorPending` indicates an observed gesture, unconsumed change or unresponsive editor. A silent internal preset edit can require Apply before it is detected. `parameterPreview` indicates a live schedule touched by the editor. Its `activeRevision` is zero until acknowledgement or replacement. Read `revision` for the committed project. Revision-pinned rendering checks editor synchronization before admission and never borrows the live processor. See [ADR-023](../decisions/0023-vst3-instrument-admission.md).
