# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Seven static module targets, desktop-independent CLI and opt-in JUCE application. Windows validation is recorded in [verification](../verification/README.md). |
| Musical state | Implemented for single-lane MIDI | Reusable MIDI sources and track placements, linked and independent duplication, Make Unique, constant tempo and scoped persistent identities. [Patterns](../engineering/midi-patterns.md) |
| API | Windows L3 and L5 for the MIDI slice | 29 registry commands, revision-bound source and placement pages, preview, commit and shared undo/redo through the existing desktop, headless and authorized clients. [Protocol](../engineering/live-protocol.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Format 2 and format 1 migration | Coordinated publication, [Windows process recovery](../verification/windows-project-recovery.md) and [copy-based migration](../engineering/project-formats.md). Owner recovery acceptance, physical power loss and asset storage remain open. |
| Audio | Reference playback and export implemented | Windows reference output via JUCE and scoped runtime control. Offline mono PCM16 WAV plus [revision-pinned rendering and time-domain analysis](../engineering/render-analysis.md). |
| Desktop | Windows MIDI workspace implemented | Arrangement, collapsible Patterns library and source-aware piano roll share snapshots, edits and history. [Pattern verification](../verification/windows-pattern-composition.md) and [Windows MIDI verification](../verification/windows-midi.md) track technical and owner checks. |
| Agent integration | Authorized Windows L5 slice implemented | Separate MCP adapter exposes revisioned MIDI, runtime controls and scoped audio feedback. Scripting and the extension SDK remain planned. [Transport verification](../verification/windows-transport.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
