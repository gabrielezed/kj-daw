# Musical API coverage

Levels identify access paths: L0 model behavior, L1 typed in-process interface, L2 machine-invocable headless file access, L3 external access to the active desktop session, L4 script runtime, L5 MCP tools. L4 and L5 are independent. The desktop and CLI share commands and project state semantics. A CLI process constructs its own Session from a file.

| Surface | Shared route | Level and evidence |
| --- | --- | --- |
| Initial tempo, conductor tempo markers | `tempo.add-point`, `tempo.edit-point`, `tempo.move-point`, `tempo.remove-point` | L1–L3 and L5. Legacy `project.set-tempo` remains for single-point maps. |
| Conductor meter markers | `meter.add-point`, `meter.edit-point`, `meter.move-point`, `meter.remove-point` | L1–L3 and L5 with validated bar boundaries and atomic edits. |
| Effective timing and navigation | Project tempo and meter indexes, `tempo.list`, `meter.list`, `timing.position` | L1, Windows L3/L5 revision-bound queries. Viewport and navigation stay workspace-local. |
| Track add, rename and remove | `tracks.add`, `tracks.rename`, `tracks.remove` | Windows L3 and L5, registry parity and live previews. MCP reads unsaved GUI tracks. |
| Track instrument and sound editing | `devices.assign-instrument`, `devices.set-parameter`, `devices.reset-parameters`, `devices.tracks` | L1–L3 and L5 through device discovery. The descriptor-driven editor uses a checked commit per gesture and the same undo. Discovery rows may carry `binding`, which marks a position within an audio binding ([ADR-035](../decisions/0035-sampler-editing.md)); the editor draws those as waveform markers. `group` places parameters in titled knob panels. Numeric production aliases remain available through their legacy profile. |
| Admitted external instrument and editor checkpoint | Existing device assignments, parameters, track queries and production-stereo profile. Local typed checkpoint applies opaque configuration atomically. | Windows L1, L3 and L5 for bounded device discovery, assignment, parameters, render and undo. Transport status reports editorPending and parameterPreview. During a live preview activeRevision is zero. Scan, admission, opaque capture and original editor stay local. [Evidence](../verification/windows-vst3-instruments.md) |
| Immutable audio library | `assets.list`, `assets.rename`, `assets.remove` | L1–L3 and L5, revision-bound enumeration and shared edits. File admission and restore use local verified handles through the desktop and L2. Approved remote file selection remains open. |
| Device audio binding | `devices.bind-audio`, `resources.tracks` | L1–L3 and L5. Resource-aware discovery advertises requiredness, channel compatibility and cardinality. The editor and batch route use the same command and undo. |
| Track and master mix | `tracks.set-gain`, `tracks.set-pan`, `tracks.set-mute`, `tracks.set-solo`, `master.set-gain`, `production.tracks` | L1–L3 and L5, persistent mix and revisioned settings. |
| Region fades and crossfades (AUDIO-002) | `audio-regions.set-fades region fadeIn fadeOut` in asset frames; `audio-regions.trim` and `.split` keep fades on their ends | Unit tests for validation, trim and split, persistence, edit parsing, equal-power fade shape and constant-power crossfades. Routing operation profile. |
| Item properties (AUDIO-002) | `audio-regions.set-properties region gain muted reversed colour`; split and trim keep reversed order; F2, the region menu and Heal Splits in the desktop | `[items]` unit tests for gain, mute, reverse playback, reversed split, persistence and edit parsing; production desktop workflow. Routing operation profile. |
| Item groups (AUDIO-002) | `audio-regions.set-group region group`; Ctrl+G, Ctrl+Shift+G and the region menu in the desktop | `[items]` unit tests for the edit API, persistence and split; production desktop workflow. Routing operation profile. |
| Glue (AUDIO-002) | Desktop only: Alt+G and the Edit menu. No edit operation, because rendered media cannot cross the edit protocol. | `[items]` unit test that glued audio plays the same; production desktop workflow. |
| Take gain and normalization (AUDIO-002, ADR-034) | `audio-regions.set-take-gain region gain`; Normalize Items in the Edit and region menus | `[items]` unit tests for peak normalization of a split piece, persistence and edit parsing; production desktop workflow. Routing operation profile. |
| Takes and comping (AUDIO-002, ADR-034 phase 2) | `audio-regions.add-take region asset offset select`, `.select-take region index`, `.remove-take region index others`; desktop Takes submenu, T, Implode Items into Takes | `[items]` unit test for swapping, split alignment, comping playback, persistence and removal; production desktop workflow. Routing operation profile. |
| Parameter automation (AUTO-001) | `automation.list`; `automation.set channel slot "parameter" points` with `tick:value,...` or `none` | Unit tests for validation, persistence, edit parsing, gain ramps and plug-in delivery; desktop workflow for automation mode. MCP `kj_query` kind `automation` and the routing operation profile. |
| Plug-in discovery and loading | `plugins.list`; `inserts.add` and `devices.assign-instrument` load an offered type | Windows L3 and L5 (`kj_query` kind `plugins`) with `project.read`. Scanning stays desktop-only; the headless CLI has no plug-in host. |
| Arrangement copy, cut and paste | GUI composes `clips.duplicate`, `clips.place-source`, `audio-regions.add` and removals | GUI only as a gesture. Agents and scripts call those commands directly. Snap is workspace view state. |
| Live stereo peak readings | `transport.meters` | Windows L3 and L5 with `transport.read` and `project.read`. Runtime observation. |
| Plug-in delay compensation | `transport.latency`, `transport.status` `latencyFrames` and `compensation`, render `compensationFrames` | L3 and L5 (`kj_transport_latency`) with `transport.read` and `project.read`. Runtime observation of the published plan. [ADR-031](../decisions/0031-serial-compensation-proposal.md) |
| Clip add, placement and cross-track drag | `clips.add`, `clips.move` | Windows L3 and L5, live previews and arrangement update after MCP move |
| Clip properties, resize, duplicate and delete | `clips.rename`, `clips.resize`, `clips.duplicate`, `clips.remove`; multi-edit composes one batch | Windows L3 and L5, live previews and shared command tests |
| Pattern library and source properties | `sources.add`, `sources.rename`, `sources.resize`, `sources.duplicate`, `sources.remove`, `sources.list` | L1–L3 and L5. List metadata includes length, placement count and note count. |
| Reuse and variation | `clips.place-source`, `clips.duplicate-linked`, `clips.make-unique`, `clips.rebind-source`, `clips.list` | L1–L3 and L5. Rebind is programmatic. Clip pages expose source relationships. |
| Multi-instrument pattern and lane lifecycle | `patterns.add/rename/resize/duplicate/remove`, `pattern-lanes.add/rename/bind-track/reorder/remove` and revision-bound pattern and lane pages | L1–L3 and L5 via pattern discovery. New Instrument Track composes track, instrument and lane in one desktop transaction. |
| Whole-pattern arrangement | `pattern-placements.add/move/duplicate/make-unique/remove`, `pattern-placements.list`, `clips.list-ordinary` | L1–L3 and L5 via pattern discovery. Ordinary and multi-instrument placements share the arrangement. |
| Channel Rack notes and velocity | Ordered `sources.add-note`, `midi.edit-note` and `midi.remove-note` commands | Same canonical edit paths as Piano Roll, version 1. Grid, pitch selection and paint previews are workspace-local. |
| Pattern loop | `transport.loop-pattern` and existing transport status, seek, pause and stop | L1, Windows L3/L5 with `transport.control`. Transient, with the actual track instruments and mixer. |
| Source piano roll | `sources.add-note`, `sources.move-notes`, `sources.quantize-notes`, `sources.duplicate-notes`, `sources.notes.list`; direct note edit/remove use the note ID | L1–L3 and L5. Clip-scoped note queries and editing also resolve the canonical source. |
| Note creation, resize, velocity and delete | `midi.add-note`, `midi.edit-note`, `midi.remove-note`; polyphony and multi-selection supported | Windows L3 and L5, MCP edit, add and removal with desktop/audio checks |
| Move, transpose, quantize and duplicate notes | `midi.move-notes`, `midi.quantize-notes`, `midi.duplicate-notes` | Windows L3 and L5, live previews and shared command tests |
| Paste musical content | Ordered `midi.add-note` batch using a clip ID and explicit positions | Windows L3 and L5 for explicit insertions. Clipboard and paste position stay workspace-local. |
| Snapshot and history | Revision-bound track, clip and note pages; `Session::preview/commit/undo/redo` | Windows L3 and L5, preview isolation, revision conflicts and shared undo/redo |
| Open, save and export | Persistence and offline renderer | L2, GUI round-trip and headless checks |
| Interrupted project recovery | [Project storage ownership and recovery](project-recovery.md) | Desktop and L2 headless. Local file authority stays outside session IPC and MCP. |
| Seek, play, pause and stop | Shared typed runtime action in desktop `Transport` | Windows L3 and L5 with `transport.control`. No project revision or history effect. |
| Transport and device observation | Desktop `Transport` and JUCE device lifecycle metadata | Windows L3 and L5 with `transport.read` or `device.read` respectively. |
| Audition and configure an endpoint | Desktop `Transport` and JUCE device adapter | Desktop only. |
| Selection, viewport, focus, properties visibility and theme | Workspace state | Windows L3 and L5 read-only selection query. Viewport, focus, properties and theme remain workspace-local. |
| Revision or transaction-candidate rendering | Immutable project and canonical preview, reference audio worker | L1 C++, file-based L2 through headless render/analyze, scope-gated Windows L3/L5 with `audio.render` |
| Signal measurements | Immutable PCM16 and time-domain DSP | L1 C++, L2 headless aggregates, Windows L3/L5 with `audio.analyze` |
| Local stereo export and cancellation | Snapshot, shared production mixer, streamed PCM16 publication | Desktop chooser, overwrite confirmation, progress and Cancel. L2 `render --stereo` with optional range, rate, overwrite, report and Ctrl+C. [Local export](production-export.md) |
| Retained stereo analysis | Production profile and PCM16 per-channel measurements | L2 file-based analysis and L3/L5 scoped, revision-pinned temporary render and analysis. Durable external export remains API-004-EXPORT. |

`kj-headless discover` emits ordered fields, units and bounds, permission labels, result and failure semantics for 37 operations. Existing field lists in version 1 remain compatible. The batch adapter checks record size and note ID lists. The Session checks scoped IDs and musical bounds, rejects stale bases, and publishes successful batches atomically. No-op batches leave history and redo intact. Reads and offline export are separate CLI routes.

`kj-headless discover-production`, IPC `api.discover-production` and MCP production discovery list the 44-operation registry and instrument parameters. [Instrument and mixer semantics](native-production.md) define unit conversion, replacement and gesture boundaries.

`kj-headless discover-devices`, IPC `api.discover-devices` and MCP device discovery expose 45 canonical operations, stable descriptor IDs and typed values. [Device state and commands](device-providers.md) apply equally to a separately registered test or production provider.

`kj-headless discover-patterns`, IPC `api.discover-patterns` and MCP discovery with `patterns: true` expose 63 operations, preserving earlier profiles. Complete arrangement clients read `clips.list-ordinary` and `pattern-placements.list`. See [Channel Rack](channel-rack.md#programmatic-access).

The [canonical registry](../../modules/api/api.cpp) defines each musical mutation. Mutations require `project.write` for preview and commit, share the checked base revision and failure-atomic `Session` transition, and return the [live receipt or structured errors](live-protocol.md#response-envelope). Read queries require `project.read`. The live session checks page revisions, entity references and bounds. Live bounds are 64 operations and 8,192 new IDs across all three namespaces per transaction. The live test checks all 37 entries against headless discovery and checks the legacy 29-entry response separately.

The [interaction inventory](../design/interaction-model.md) maps native controls to shared paths. [Windows MCP verification](../verification/windows-mcp.md) covers the original MIDI operations, representative commits and shared history. [Pattern verification](../verification/windows-pattern-composition.md) tracks the new source and placement workflow. [Windows transport verification](../verification/windows-transport.md) covers direct IPC, MCP and GUI runtime control. Audition, device configuration, export, event streaming, durable history and L4 scripting remain outside this live runtime slice.

The [retained fixture](../verification/windows-retained-processors.md) uses existing device assignment, parameter and preview transactions and stereo rendering in process. Format 7, API 1 and the 63-operation profile remain unchanged. No external scan, execution, native editor or state checkpoint authority is exposed. [Independent retained MCP verification passed](../verification/windows-processor-lifecycle.md). [Transport status](live-transport.md) adds preparation, pending intent and active/requested identity under the same permissions.

The [workspace studies](../design/layouts.md) add no callable operations. Destination, insert and send edits use the routing profile below.

## Routing profile

`kj-headless discover-routing`, IPC `api.discover-routing` and MCP `routing: true` expose 84 operations including the 63 pattern operations. Read `effectTypes` for ID, display name and `kind`. Kernels add control, integer range and default. Processor effects add schema, publisher, version, fingerprint and parameter descriptors ([ADR-029](../decisions/0029-processor-effects.md)). Query `routing.list` or MCP kind `routing` with revision, offset and limit. Each track then group carries its ID, name and ordered inserts with availability. Tracks report output, send and sendGain. Groups report gain and master output. Headless `inspect` returns the persisted records. See [format 10](project-formats.md).

| Desktop action | API 1 operation and fields |
| --- | --- |
| Add or delete group | `groups.add name`, `groups.remove group` |
| Group fader | `groups.set-gain group gain` |
| Main destination | `routing.output track destination` |
| Post-fader destination and level | `routing.send track destination gain` |
| Add or remove slot | `inserts.add channel type value`, `inserts.remove channel slot` |
| Up or down | `inserts.move channel slot position` |
| Bypass or parameter | `inserts.bypass channel slot bypass`, `inserts.set channel slot value` |
| Master FX chain | All `inserts.*` operations with channel 0. [Master-only dirty status](../verification/windows-mix-foundation.md) uses the existing project query. Prepared delay is desktop-only. |
| FX chain: plug-in parameter | `inserts.set-parameter channel slot parameter value` with `b:`, `i:` or `f:` values. Plug-in editor gestures commit a desktop-local insert checkpoint. |
| Drag a track header to a new position | `tracks.move track parent position` |
| S or Edit > Split at the playhead | `clips.split clip at`, `audio-regions.split region at` |
| Drag, trim or delete an audio region | `audio-regions.move region track start`, `audio-regions.trim region start offset frames`, `audio-regions.remove region` |
| Place an asset as a region | `audio-regions.add track asset start offset frames` |

L1–L3 and L5 use checked preview, commit and in-session history. Reads need project.read and writes need project.write. Commands return created IDs in order. Channel is a track or group ID. Destinations are group IDs, zero selects master or disables send. Position is zero-based inside the same chain. Bypass is 0 or 1. Gain is centi-dB from −6000 to 1200 with −6001 for silence. Use quoted type and name in batches. Missing entities, invalid references, bad values, limits and stale revisions fail atomically. No script runtime. [Checks](../verification/windows-routing.md)

Group edits participate in the shared desktop dirty flag. The [close regression](../verification/windows-routing.md#group-only-close-regression) exercises the desktop path. No new operation or wire change.

API 1 routing adds `tracks.add-child parent:trackId name:string` and `tracks.set-audio track:trackId asset:audioAssetId start:tick`. Use a manifest ID or clear with asset and start both zero. Read `parent`, `audioAsset` and `audioStart` via `routing.list`. `tracks.set-parent track:trackId parent:trackId` moves a track with its subtree under another track, or to the root end with parent zero, as one undoable edit. Cycles and hierarchies deeper than eight levels are rejected ([ADR-027](../decisions/0027-track-reparenting.md)). Remote calls cannot import local paths. Workspace selection and pane visibility stay local.

Inline BPM uses the existing `tempo.edit-point` at a captured ID and revision. Desktop conversion precedes the existing admission batch. Stored media still uses `audio/wav`. API 1 adds no file access or operations. See [import contract](audio-assets.md).

## Editing, effects and layouts (UX-002)

`routing.list` ends with a `master` entry (ID 0, gain and inserts) and reports each track's `regions` with ID, asset, start, offset and frame count, and each processor insert's `kind` and `device` state. Region edits, clip splits and track moves are revision-checked, failure-atomic and share undo with the desktop ([ADR-028](../decisions/0028-audio-regions-and-track-order.md)). The MCP adapter reads these operations from live discovery and accepts `audioRegionId` arguments without adapter changes.

Ruler right-click tempo and time signature changes use the existing `tempo.*` and `meter.*` operations. Click-to-seek, Go to start and Go to end move the local transport. The docked mixer, its height, the Producer and Sound Engineer layouts, the FX chain window and waveform zoom are workspace presentation and add no operations. Zoom around the play cursor, floating windows and Track > Plug-ins (automatic discovery, rescan, folders and report) add none either; a plug-in loaded on first use is then reachable through the existing discovery and `inserts.*` or instrument operations. New Project and Close share the unsaved-changes confirmation.
