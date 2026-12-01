# Product requirements

**Approved direction** derives from the [Project Vision](../../PROJECT_VISION.md) and its primary source. The [traceability matrix](README.md) describes the candidate state.

| ID | User or platform outcome | Release acceptance scenario |
| --- | --- | --- |
| REQ-01 | Full desktop music production without agent services | A musician records or imports audio, creates MIDI, arranges, mixes and exports with only the desktop and no agent configured |
| REQ-02 | Stable editable musical objects | Save/reopen retains each entity, owner and musical position; incompatible references produce structured failures |
| REQ-03 | Full API coverage and reversible edits | Exercise every inventory-listed musical action through the desktop and programmatic operations and compare resulting objects and history |
| REQ-04 | Safe portable project storage | Open an earlier supported project, recover after an interrupted save and relink a missing asset without losing edits |
| REQ-05 | Musical variants and revision provenance | Make independent rhythm and mix variants, listen, integrate selected edits and surface conflicting edits |
| REQ-06 | Correct audio and multicore processing | Compare serial and parallel fixture outputs and meet a declared deadline and underrun budget on named devices |
| REQ-07 | Native plugin hosting | Scan, instantiate, automate, restore and recover missing plugins for each advertised platform and format |
| REQ-08 | Authorized agent execution and general-purpose scripting | A fresh client discovers operations, implements an original edit, compares output and publishes with user permission; cancellation and stale writes preserve state |
| REQ-09 | Audio observation for musicians and agents | Render a stem, measure signal and compare before/after with aligned scope and units |
| REQ-10 | Extensibility | An independently built extension negotiates a version, declares permissions and fails cleanly when incompatible |
