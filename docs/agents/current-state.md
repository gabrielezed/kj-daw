# Current implementation

| Area | Status | Evidence or boundary |
| --- | --- | --- |
| C++20 build | Implemented | Seven static module targets, desktop-independent CLI and opt-in JUCE application. Windows validation is recorded in [verification](../verification/README.md). |
| Musical state | Partially implemented | Dynamic MIDI tracks, nested clips and notes, global constant tempo, scoped persistent entity IDs. Tempo/meter maps and independent clip sources remain planned. |
| API | Windows L3 for the MIDI slice | Typed command interface, headless CLI and authorized Windows access to the open workspace. Sixteen registry commands, paged project reads, preview, commit and shared undo/redo. [Protocol](../engineering/live-protocol.md) |
| Transactions and undo | Implemented for the slice | Preview, stale-base rejection, atomic commit and in-memory undo/redo. Persistent revisions, diff and variants are specified. |
| Project storage | Implemented for format 1 | UTF-8 bounded project records, staged replacement and reopen. Asset store, crash durability and host file coordination are specified. |
| Audio | Reference playback and export implemented | Windows output via JUCE and bounded polyphonic MIDI playback. Independent offline PCM16 mono export. Plugin graphs and production instruments remain specified. |
| Desktop | Windows MIDI workspace implemented | Arrangement and piano roll use shared edits, snapshots and typed IDs. Project lifecycle, themes, on-demand properties, click-to-draw notes, piano audition, group editing, start quantization, velocity and output settings are functional. See [Windows MIDI verification](../verification/windows-midi.md) for checked behavior and open acceptance. |
| Agent integration | Authorized Windows MCP slice implemented | Separate stdio adapter exposes revisioned queries, preview, atomic MIDI writes and shared history through the existing desktop grants. Scripting and the extension SDK remain planned. [MCP verification](../verification/windows-mcp.md) |

[Requirements and check mapping](../specifications/README.md) · [Milestones](../roadmap/README.md)
