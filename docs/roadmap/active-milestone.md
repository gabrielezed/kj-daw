# MIDI-EDIT-01 MIDI editing maturity

**Status: VERIFY.** Deliver an editable, repeatable native MIDI workflow and its discoverable programmatic equivalent. [Backlog](backlog.md) owns task status.

Scope: MIDI-001/002, API-001, QA-001, DEV-001, and playback evidence for RT-001. The previous Windows MIDI baseline is the prerequisite. Linked patterns, real-time IPC, new instruments, routing, scripting and MCP are outside this increment.

Acceptance requires clip and note creation, chord editing, group move, velocity, quantization, duplicate, delete/undo, playback, save/reopen and export. Run typed registry, headless, desktop parity, preview/transaction, playback and visual checks. OS-routed checks and owner acceptance are independent gates. [Verification](../verification/windows-midi.md)

Close the owner gap first. Then take API-002 using the [same-session design](../engineering/live-session.md). ARR-001 needs a migration and can progress independently once the MIDI contract is stable.
