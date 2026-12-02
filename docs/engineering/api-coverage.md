# Musical API coverage

Levels are cumulative access paths: L0 model behavior, L1 typed in-process interface, L2 machine-invocable headless file access, L3 external access to the active desktop session, L4 script runtime, L5 MCP tools. The desktop and CLI share commands and project state semantics. A CLI process constructs its own Session from a file.

| Surface | Shared route | Level and evidence |
| --- | --- | --- |
| Tempo field | `project.set-tempo`, milli-BPM | Windows L3, IPC commit and concurrent revision test |
| Track add, rename and remove | `tracks.add`, `tracks.rename`, `tracks.remove` | Windows L3, live registry parity and shared command tests; second client reads unsaved GUI track |
| Clip add, placement and cross-track drag | `clips.add`, `clips.move` | Windows L3, live registry parity and shared command tests; IPC move reaches arrangement |
| Clip properties, resize, duplicate and delete | `clips.rename`, `clips.resize`, `clips.duplicate`, `clips.remove`; multi-edit composes one batch | Windows L3, live registry parity and shared command tests |
| Note creation, resize, velocity and delete | `midi.add-note`, `midi.edit-note`, `midi.remove-note`; polyphony and multi-selection supported | Windows L3, IPC edit, add and removal with desktop/audio checks |
| Move, transpose, quantize and duplicate notes | `midi.move-notes`, `midi.quantize-notes`, `midi.duplicate-notes` | Windows L3, live registry parity and shared command tests |
| Paste musical content | Ordered `midi.add-note` batch using a clip ID and explicit positions | Windows L3 for explicit insertions. Clipboard and paste position stay workspace-local. |
| Snapshot and history | Revision-bound track, clip and note pages; `Session::preview/commit/undo/redo` | Windows L3, preview isolation, merge-free conflict handling and shared undo/redo |
| Open, save and export | Persistence and offline renderer | L2, GUI round-trip and headless checks |
| Seek, play, stop, audition and configure an endpoint | Desktop `Transport` and JUCE device adapter | Desktop only, outside the persistent registry; device verification |
| Selection, viewport, focus, properties visibility and theme | Workspace state | Windows L3 read-only selection query. Viewport, focus, properties and theme remain workspace-local. |

`kj-headless discover` emits ordered fields, units and bounds, permission labels, result and failure semantics for the 16 operations. Field lists in version 1 remain compatible. The batch adapter checks record size and note ID lists. The Session checks scoped IDs and musical bounds, rejects stale bases, and publishes successful batches atomically. No-op batches leave history and redo intact. Reads and offline export are separate CLI routes.

Every registered operation listed above is a mutation with its field schema in the [canonical registry](../../modules/api/api.cpp). All require `project.write` for preview and commit, share the checked base revision and failure-atomic `Session` transition, and return the [live receipt or structured errors](live-protocol.md#response-envelope). Read queries require `project.read`. Page revisions are checked against the live session, with format, missing entity, range and conflict errors per the protocol. Live bounds are 64 operations and 8,192 new entity IDs per transaction. Live discovery tests compare all 16 schema entries with headless discovery and integration tests exercise representative operations in two processes.

The [interaction inventory](../design/interaction-model.md) maps native controls to the shared typed commands, [contract tests](../../tests/unit/core.cpp) and [desktop parity](../../modules/ui/workspace/WorkspaceVerification.cpp). See [Windows live verification](../verification/windows-live-session.md) for two-process evidence and open checks. Transport, device status, audition and file effects are outside live IPC. Event streaming, durable history, L4 scripting and L5 MCP remain in the [backlog](../roadmap/backlog.md).
