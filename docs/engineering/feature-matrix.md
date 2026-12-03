# Feature matrix

GUI and tests distinguish component, native and owner evidence. “Live” means authorized external access to the open application. NA means the dimension does not apply. See [coverage](api-coverage.md), [backlog](../roadmap/backlog.md) and [verification](../verification/windows-midi.md).

| Requirement / capability | Core and command/query | Programmatic / headless | GUI | Persistence | Live | Automated / native / owner | Remaining |
| --- | --- | --- | --- | --- | --- | --- | --- |
| REQ-02/04 Project lifecycle and model | Project, Session, coordinated project storage | File create/inspect/validate/apply/recover/migrate | New/open/save, guarded close, recovery choices and read-only opening | v2, reads v1 | L3 and L5 session and revision queries with lifecycle binding; files remain local | PASS [process recovery](../verification/windows-project-recovery.md), copy-based migration and reopen; owner pending | PERSIST-001 |
| REQ-02 Musical time | Integer ticks, constant tempo | SetTempo and tick fields | 4/4 ruler, snap, seek | Tempo persisted | Windows L3 and L5 tempo read and write | PASS time, playback and MCP write; owner pending | Tempo and meter maps |
| REQ-03 Tracks and arrangement | Typed track/clip operations | L2 via batch | Create/edit/move/duplicate | v1 | Windows L3 and L5 pages and mutations | PASS parity and MCP move; owner pending | ARR-001 |
| REQ-02/03 Reusable MIDI sources | Typed source and placement relationships | L2 batch and project files | Collapsible pattern library, linked duplication, Make Unique, shared note editor | v2 | Windows L3 and L5 registry, paged source and note queries and relationship receipts | PASS GUI, IPC and MCP persistence parity; owner pending | ARR-001 |
| REQ-01/03 Piano roll | Typed note and group edits | L2 via batch | Draw/move/resize/transpose/velocity/quantize | v1 | Windows L3 and L5 pages and mutations | PASS parity, native insert at 96 DPI, MCP edit with GUI and audio; owner pending | MIDI-001/002 |
| REQ-02 Patterns and MIDI events | Notes owned by clips; independent duplicates | L2 notes/duplicates | Note editing | v1 notes | Windows L3 and L5 registry | PASS shared notes/copy and MCP previews; owner pending | Linked sources, CC/MPE, step sequencing and MIDI input |
| REQ-06 Transport/audio engine | Sample plans and reference sine voices | L1 runtime; offline renderer L2 | Play/pause/stop/seek/audition | Runtime only | L3 IPC and L5 MCP observation and control, scoped separately | PASS [runtime tests](../verification/windows-transport.md); owner pending | RT-001, multicore scheduling |
| REQ-06/09 Reference render and analysis | Immutable mono PCM16, peak/RMS, saturation and waveform | L1 jobs/DSP and L2 WAV and file-based analysis | WAV export, scoped consent | WAV file only | L3 IPC and L5 MCP jobs | PASS [technical workflows](../verification/windows-render-analysis.md). Owner pending | Durable export, spectral, loudness, stereo, transient, asset and live analysis |
| REQ-05 History | In-memory undo/redo | L1 Session | Undo/redo | No history save | Windows L3 and L5 shared revision-checked undo/redo | PASS shared desktop and MCP history; owner pending | HISTORY-001 |
| REQ-04 Audio assets/editing/recording | Planned | No | No | No | No | Not run | Assets and recovery contracts |
| REQ-06 Mixer/routing/automation/modulation | Planned | No | No | No | No | Not run | MIX-001 |
| REQ-07 Plugin hosting | Planned | No | No | No | No | Not run | PLUGIN-001 |
| REQ-08 Authorized same-session access | Shared workspace and revisioned commands | PowerShell reference client and official MCP stdio adapter | Enable, approve scopes, revoke and disable | In-memory grants | Windows L3 and L5 for supported MIDI operations | PASS [deterministic client](../verification/windows-mcp.md); owner pending | Native consent playtest, API-003/004/005 |
| REQ-08/10 Scripting and extension SDK | Specified | No | No | No | No | NOT RUN | L4 execution and isolation design |
| REQ-01 Workspace and accessibility | Workspace-local | NA | Themes, on-demand inspector, focusable controls | User prefs | No | PASS capture; screen reader/owner pending | QA-001 |
