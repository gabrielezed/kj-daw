# Current engineering handoff

Start on `codex/refoundation` with [current state](current-state.md), [Git workflow](git-workflow.md), [continuity rules](development-continuity.md), [active milestone](../roadmap/active-milestone.md) and the [backlog](../roadmap/backlog.md). Preserve owner projects and keep new evidence under an isolated local run directory.

## Baseline and recently completed

Source `48d1e3272d16101b40e55ddfab72dc0d036423f2` identifies the Windows Release playtest build. MIDI-001 has verified component and 96-DPI Win32 input paths. API-001 has a typed registry, L2 discovery and GUI/API parity. DEV-001 added the continuity workflow. The Windows JUCE editor, typed Session and headless file operations are the executable baseline. Workspace and CLI parity is checked on immutable snapshots. The bundled demo opens as a new copy. The build identifies its source in Help → About KJ and with `--build-info <report-directory>`. See the [Windows MIDI record](../verification/windows-midi.md) for executable provenance, limits and reproduction steps.

## Incomplete work, gates and next steps

MIDI-EDIT-01 remains VERIFY. The original owner report is open. The linked report lists all reproduction commands, device and visual evidence, and checks still due. No licensing or product direction decision is required to run the playtest.

1. Complete MIDI-001 and QA-001 with the owner on the identified build. Capture project origin, exact pointer/keyboard sequence, theme, scale and build identity if input fails. Keep native harness and owner tests separate.
2. Proceed with API-002 after API-001 and the MIDI acceptance findings. The [live-session design](../engineering/live-session.md) specifies shared Session ownership, current-user local access, authorization, stale-base rejection, snapshot, mutation and undo. Accept when a second process observes an existing desktop project and commits one reversible edit with matching state and history. Record an ADR for the chosen session boundary and transport.
3. Keep ARR-001 and PERSIST-001 queued for explicit source identity, format migration and interruption evidence. Take RT-001 for callback and device cases still open in the backlog.
