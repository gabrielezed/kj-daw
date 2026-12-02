# Musical API coverage

Levels are cumulative access paths: L0 model behavior, L1 typed in-process interface, L2 machine-invocable headless file access, L3 external access to the active desktop session, L4 script runtime, L5 MCP tools. The desktop and CLI share commands and project state semantics. A CLI process constructs its own Session from a file.

| Surface | Shared route | Level and evidence |
| --- | --- | --- |
| Tempo field | `project.set-tempo`, milli-BPM | L2, registry and desktop parity |
| Track add, rename and remove | `tracks.add`, `tracks.rename`, `tracks.remove` | L2, registry and headless fixture; add in desktop parity |
| Clip add, placement and cross-track drag | `clips.add`, `clips.move` | L2, registry and desktop parity |
| Clip properties, resize, duplicate and delete | `clips.rename`, `clips.resize`, `clips.duplicate`, `clips.remove`; multi-edit composes one batch | L2, registry and headless fixture; resize and duplicate in desktop parity |
| Note creation, resize, velocity and delete | `midi.add-note`, `midi.edit-note`, `midi.remove-note`; polyphony and multi-selection supported | L2, registry and desktop parity |
| Move, transpose, quantize and duplicate notes | `midi.move-notes`, `midi.quantize-notes`, `midi.duplicate-notes` | L2, registry and desktop parity |
| Paste musical content | Ordered `midi.add-note` batch using a clip ID and explicit positions | L2, desktop parity; clipboard and paste location are GUI state |
| Snapshot and history | `Session::snapshot/preview/commit/undo/redo`; CLI preview and file inspection | L2 snapshot, preview and commit; in-memory undo/redo L1; GUI parity |
| Open, save and export | Persistence and offline renderer | L2, GUI round-trip and headless checks |
| Seek, play, stop, audition and configure an endpoint | Desktop `Transport` and JUCE device adapter | Desktop only, outside the persistent registry; device verification |
| Selection, viewport, focus, properties visibility and theme | Workspace state | UI-only, no musical mutation |

`kj-headless discover` emits ordered fields, units and bounds, permission labels, result and failure semantics for the 16 operations. Field lists in version 1 remain compatible. The batch adapter checks record size and note ID lists. The Session checks scoped IDs and musical bounds, rejects stale bases, and publishes successful batches atomically. No-op batches leave history and redo intact. Reads and offline export are separate CLI routes.

Persistent mutation routes above are COVERED at L2. History and runtime control are PARTIAL, active-session access is PLANNED TRANSPORT, scripting and MCP are MISSING at runtime, and selection and layout are UI ONLY. See the [interaction inventory](../design/interaction-model.md) for keyboard and pointer entries. Source entry points are [Workspace dispatch and clipboard](../../modules/ui/workspace/Workspace.cpp), [Arrangement gestures](../../modules/ui/arrangement/Arrangement.hpp), [PianoRoll gestures](../../modules/ui/piano_roll/PianoRoll.hpp) and [Inspector fields](../../modules/ui/inspector/Inspector.hpp). Each submits typed commands through [WorkspaceState](../../modules/ui/core/WorkspaceState.hpp). The [typed variants](../../modules/commands/include/kj/session.hpp), [registry](../../modules/api/api.cpp) and [Session validation](../../modules/commands/session.cpp) are the executable sources for discovery, revision, errors and history. Tests are [registry and transaction contracts](../../tests/unit/core.cpp), [headless workflow](../../tests/integration/headless.cmake) and [GUI parity](../../modules/ui/workspace/WorkspaceVerification.cpp).

For L3 through L5, see [live-session design](live-session.md) and [backlog](../roadmap/backlog.md). Current gaps include live queries and events, durable history, external undo, transport and audition control, arrangement sources, agents and scripts. [Current verification](../verification/windows-midi.md) records the exact coverage and artifact.
