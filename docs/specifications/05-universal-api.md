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
