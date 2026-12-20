# Universal DAW API

[Live transport](../engineering/live-transport.md) uses a typed runtime contract and separate authorization. It is discoverable alongside musical operations. Runtime commands do not change project revision, history or dirty state.

**Baseline contract for REQ-03.** `Session::snapshot` returns the revision and immutable project. `preview`, `commit`, `undo` and `redo` operate against that revision. `kj-headless discover` emits JSON with API version, tick resolution, batch limit, operation names, ordered input field descriptors and logical write permissions. The same registry maps text names to typed commands. The CLI has the caller's process permissions. The [live gateway](../engineering/live-protocol.md) applies the permission labels to the active desktop session and advertises its own limits.

The batch starts with `KJ-EDIT 1`. Each subsequent line is an operation name followed by ordered fields from discovery. Numeric fields are decimal. Names are quoted UTF-8 with escaped quote and backslash. Comments and empty lines are invalid. Placement starts are in project time. Note starts are source-relative. IDs resolve in operation order. The C++ receipt lists allocations in order within each namespace. `project.set-tempo` takes milli-BPM. `midi.edit-note` replaces a note's time, pitch and velocity. Group commands take 1–1024 comma-separated unique note IDs, subject to the 1,024-byte text record limit. Move accepts signed ticks and semitones. Quantization snaps to the nearest legal source-relative grid line with ties upward. Duplicate allocates notes immediately after the selected span. Notes must fit within the source.

The [pattern operations](../engineering/midi-patterns.md) preserve legacy clip command names and their ordered fields. Clip-scoped note edits resolve the source. Legacy `clips.duplicate` remains independent. `clips.resize` refuses a shared resize and `sources.resize` explicitly applies it to all references. `clips.list` exposes the placement's source ID. Source and source-note pages use the same revision check as track and clip pages. See the [transaction contract](06-command-and-transaction-model.md).

The [multi-instrument profile](../engineering/channel-rack.md#programmatic-access) adds pattern, lane and whole-pattern placement operations and three matching query pages. Use `patterns.resize` for lane sources, and query `pattern-placements.list` and `clips.list-ordinary` to enumerate the arrangement. On a project with pattern placements, the legacy `clips.list` method returns a version error.

The [timing operations](../engineering/timing-maps.md) add, edit, move and remove points with scoped stable IDs and dedicated allocation receipts. The legacy `project.set-tempo` is valid for a single-point map. Revision-bound timing pages and position queries use the same snapshot as the other project queries.

The [device operations](../engineering/device-providers.md) use stable device and parameter IDs and typed values in the same revision-checked transaction path as the mixer. Request `discover-devices` in headless mode or `api.discover-devices` in the live gateway for the 45 canonical operations and installed descriptors. Existing 29-, 37- and 44-operation discovery variants retain their operation schemas, including the earlier numeric production aliases.

This example assumes clip 2 references the source containing notes 3 and 4 and has room for the edits.

```text
KJ-EDIT 1
midi.move-notes 2 240 -2 3,4
midi.quantize-notes 2 160 3,4
midi.duplicate-notes 2 3,4
```

**Coverage gate.** Maintain a manifest for every reachable native musical action that names its API operation, units, preconditions, result, errors, permission and history effects. Compare a GUI-triggered action and a direct API action on equal snapshots. Workspace navigation and transient meters are excluded from persistent mutation coverage. Structured discovery supplies fields, units, bounds and operation effects. Windows live access provides independent protocol negotiation and revision-bound pages. The event envelope, semantic diff transport and batch-local references are planned. [Coverage](../engineering/api-coverage.md) records access levels and evidence. Interface version and project format version evolve independently.

The [audio extension](../engineering/render-analysis.md) exposes separately authorized and revision-pinned reference jobs in L3 and L5. It reuses canonical transaction preview for candidate sources. Core C++ jobs and file-based headless analysis are independent entry points.

The additive API 1 [routing profile](../engineering/api-coverage.md#routing-profile) advertises static effects and ten checked mixer operations. Historical inventories remain selectable.

## Full API coverage invariant

**Approved owner direction, [December 20, 2026](../reference/owner-direction-2026-12-20.md). Binding for REQ-03 and every later contract.** Every meaningful native project operation available through the desktop has an equivalent programmatic capability. Where applicable this covers:

| Capability | Meaning in KJ |
| --- | --- |
| Discovery and introspection | Registry-derived operation and query inventories with fields, units, bounds, defaults, permissions, errors and history effects; device and provider descriptors |
| Complete state inspection | A revision-pinned read reports every persistent field an operation can write. A write without a complete read is incomplete coverage. |
| Create, modify, delete and parameters | Registered operations in the shared command layer, addressed by stable IDs |
| Validation and preview | Candidate transitions and candidate renders without publication |
| Atomic transactions | Base revision, failure-atomic batches, one history step per changed batch |
| Undo and redo | Shared with the desktop and every client |
| Persistence | Saved and reopened identically; [scoped checkpoints and variants](08-version-control.md#live-musical-history-v1) (API-008) |
| Observation | Queries, render and analysis that let a client verify the resulting musical or audio state |

A desktop gesture composes public operations. A desktop path that changes the project through a local-only command, computes a value an agent cannot obtain, or admits new media without a public equivalent is a coverage gap.

**Justified exceptions.** Only these categories may stay outside the public surface, and each instance is listed in the [coverage matrix](../engineering/api-coverage.md) with its reason:

1. Workspace-local presentation: viewport, zoom, focus, pane layout, theme, snap, clipboard and selection writes. Selection remains readable.
2. Private implementation details: DSP state, prepared schedules, caches and C++ functions. Their musical effect stays observable through render and analysis.
3. Security-sensitive operations: local file selection and import paths, plug-in scanning and code loading, opaque plug-in editor checkpoints, local project file authority and grant management. Remote equivalents need a separate authority contract and never weaken the existing boundary.
4. Intrinsically physical interactions: audio endpoint audition and configuration, physical MIDI or computer-keyboard input. Their results enter the project only through public operations.

The gate is the [coverage assessment](../agents/coverage-assessment.md). Device programmability is defined in the [provider contract](../engineering/device-providers.md#programmability-contract), and provider-defined operations in [ADR-036](../decisions/0036-provider-semantic-operations.md) (proposed). A large or unbounded static tool inventory is not required: generic discovery and typed invocation are the preferred shape for MCP.
