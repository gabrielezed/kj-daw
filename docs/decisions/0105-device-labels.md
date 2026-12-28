# ADR-105 | Labels for what KJ cannot read in a device

Status: proposed, implemented for #244. Extends [ADR-078](0078-readable-device-values.md), [ADR-079](0079-device-presets.md) and [ADR-041](0041-semantic-project-diff.md).

**Context.** A plug-in keeps some settings only in its opaque state: the cabinet file that an amplifier simulator loaded, a wavetable, a sample. KJ cannot read them. An agent that compared two guitar tracks could not know which cabinet each used, and guessed. Searching the opaque bytes for file names is no answer: formats are private, compressed or encrypted, and an old name can remain after another file was loaded.

**Decision.**

- **Words, with the settings they were written for.** Each insert and instrument can hold a label of up to 160 bytes and the name of the last preset applied to it. Beside each, the project keeps a mark: one fingerprint of what KJ can read (value, parameters, bound audio) and one of the opaque state.
- **KJ never deletes or rewrites the words.** Reads compare the mark with the settings now. `current` is false once they differ, and `changed` says `hidden` when the opaque state did, `readable` when only parameters that a client can read did. When undo or a hand brings the settings back, the label is current again.
- **Operations.** `inserts.set-label` and `devices.set-label` write a label, and an empty text removes it. Writing the same words again confirms them. `outdated: 1` writes words whose settings may already differ, as when they come from another version of the project. Applying a preset stores its name; nothing else writes it. Another instrument in the same place starts without either.
- **Reads.** `routing`, `inserts`, `instruments`, `resources` and `devices.values` carry `label` and `preset` where they exist. `devices.values` also says in `hiddenSettings` whether the device keeps settings that KJ cannot read, with a note to read the label or ask.
- **Comparisons and combinations.** `label`, `labelOutdated`, `preset` and `presetOutdated` are fields of the entity. A combination brings a label over with `outdated: 1` unless the merged settings are the ones it describes.
- **Desktop.** The FX chain shows the label, or the preset without one, at the right of the effect. A lamp lights when it may be out of date, and the tooltip says why. Right-click edits it. The instrument panel has the same field. KJ first applies the changes of an open plug-in window, because the label describes them.
- **Format 34** adds the optional records `insert-label`, `insert-preset`, `instrument-label` and `instrument-preset`.

**Alternatives.** Clearing the label on every change would lose what the musician wrote after one turn of a knob. One fingerprint for everything could not tell a knob from a new cabinet. A free-form note on the track would not know which effect it describes or when it became old.

**Consequences.** The fingerprints are 64-bit change detectors, not content addresses. A plug-in that writes different bytes for the same settings marks its label too early, so the words are "may be out of date". The label is what somebody wrote: KJ does not check it.

**Evidence.** `tests/unit/device_labels.cpp`, the migration in `tests/integration/headless.cmake`, `tests/mcp/field_coverage.py` and the desktop workflow.
