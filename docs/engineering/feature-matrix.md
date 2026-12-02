# Feature matrix

GUI and tests distinguish component, native and owner evidence. “Live” means authorized external access to the open application. NA means the dimension does not apply. See [coverage](api-coverage.md), [backlog](../roadmap/backlog.md) and [verification](../verification/windows-midi.md).

| Requirement / capability | Core and command/query | Programmatic / headless | GUI | Persistence | Live | Automated / native / owner | Remaining |
| --- | --- | --- | --- | --- | --- | --- | --- |
| REQ-02/04 Project lifecycle and model | Project, Session, persistence | File create/inspect/validate/apply | New/open/save, guarded close | v1 | No | PASS file/component, owner pending | PERSIST-001 |
| REQ-02 Musical time | Integer ticks, constant tempo | SetTempo and tick fields | 4/4 ruler, snap, seek | Tempo persisted | No | PASS time and playback, owner pending | Tempo and meter maps |
| REQ-03 Tracks and arrangement | Typed track/clip operations | L2 via batch | Create/edit/move/duplicate | v1 | No | PASS parity, owner pending | ARR-001 |
| REQ-01/03 Piano roll | Typed note and group edits | L2 via batch | Draw/move/resize/transpose/velocity/quantize | v1 | No | PASS parity and native insert at 96 DPI, owner pending | MIDI-001/002 |
| REQ-02 Patterns and MIDI events | Notes owned by clips; independent duplicates | L2 notes/duplicates | Note editing | v1 notes | No | PASS notes/copy, owner pending | Linked sources, CC/MPE, step sequencing and MIDI input |
| REQ-06 Transport/audio engine | Sample plans and reference sine voices | L1 in-process; offline renderer L2 | Play/pause/stop/seek/audition | Runtime only | No | PASS software/device smoke and live note changes; owner pending | RT-001, multicore scheduling |
| REQ-06/09 Export and analysis | PCM16 WAV; analysis planned | Headless render | WAV export | WAV file | No | PASS workflow and render | Analysis and broader export |
| REQ-05 History | In-memory undo/redo | L1 Session | Undo/redo | No history save | No | PASS round-trip and undo, owner pending | HISTORY-001 |
| REQ-04 Audio assets/editing/recording | Planned | No | No | No | No | Not run | Assets and recovery contracts |
| REQ-06 Mixer/routing/automation/modulation | Planned | No | No | No | No | Not run | MIX-001 |
| REQ-07 Plugin hosting | Planned | No | No | No | No | Not run | PLUGIN-001 |
| REQ-08/10 Scripting, MCP, security, extension SDK | Specified | No | No | No | No | Not run | API-002 then MCP-001 |
| REQ-01 Workspace and accessibility | Workspace-local | NA | Themes, on-demand inspector, focusable controls | User prefs | No | PASS capture; screen reader/owner pending | QA-001 |
