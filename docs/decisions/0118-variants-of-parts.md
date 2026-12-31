# ADR-118 | Variants of parts live in the project

Status: in development under VARIANT-001. Variants of what a track plays work, for a whole track or a range. The sound of a channel follows in [ADR-128](0128-variants-of-the-sound.md). Sections and the pattern row follow in [ADR-135](0135-variants-of-a-section.md). The owner approved the direction of the prototype on December 28, 2026. The [specification](../specifications/19-variants-and-history.md) describes the behavior.

**Context.** Whole-project variants live beside the project as checkpoints ([ADR-032](0032-checkpoints-and-variants.md)). A second bass line for eight bars does not deserve a copy of the song, must switch during playback and must undo like any edit. Takes already solve this for one audio item: the active take is the item itself, the others wait beside it ([ADR-034](0034-item-takes.md)).

**Decision.**

- **The audible project stays as it is.** Tracks, clips, items and automation hold only the active versions. Playback, render, glue, analysis, comparison and every existing operation need no knowledge of variants.
- **Inactive versions wait in a new part of the project.** A `part` names a track, a range (or the sound of a track, group or master), its active variant and the stored content of the others. The pattern row has its own part. Parts of a track do not overlap.
- **Selecting swaps.** One command stores what is in the part now and installs the other content. It is one step of the shared undo.
- **Entities keep their IDs in every version.** A note that two versions share has one ID, so a difference reads "moved", not "removed and added". IDs are unique in the audible project and inside each version, and are never reused. An operation on an ID that lives only in an inactive version is refused with an error that names the variant.
- **Sources follow their use.** A version stores the MIDI sources that only it uses. A source that is also placed outside the part stays a project source, and the new version gets its own copy when it is tried.
- **Playing and sound are separate parts.** A range holds clips, items and instrument automation. The sound of a channel holds its devices, mixer settings and all their automation. Otherwise a new take would undo a mix, and a mix variant could not hold its own fader moves.
- **Automation without a target sleeps.** When the chosen sound lacks an effect that a lane controls, the lane is kept with its part and returns with the effect.
- **Edges are cut without changing the sound.** `clips.split` shortens a note at the cut. Trying a variant needs a cut that keeps the note in the left clip at full length, with the MIDI controls that it still hears. A control that is moving at the cut goes on from the nearest MIDI value. An audio item is cut only outside its fades and without stretch or pitch. Otherwise it stays whole in the part where it starts. Pieces of a cut item that still follow each other play on one clock, so that a recording at another sample rate has no click at the cut. A pedal held across the edge no longer sees a repeated key after it.
- **Files.** [Format 36](../engineering/project-formats.md) adds `part-variant`, `part`, `part-version` and the records of stored content, which reuse the present record syntax. Older files have none.
- **Another instrument drops its automation in every version**, as it does for the version that plays. The lanes name parameters of the instrument that left.
- **Comparison and combination** treat variants and parts as entities. Comparison shows stored content as a whole. Combination works inside it ([ADR-137](0137-combination-inside-versions.md)).

**Alternatives.** Hidden tracks for each version would reach every list, mixer strip and route. Layers of changes over an original, as in Houdini, keep files smaller but make each edit depend on what lies below: changing the original would silently change its variants. Storing versions as checkpoints would make each switch a history operation outside undo and would need a saved file.

**Consequences.** Validation, the comparison extractor, the saved undo budget and the MCP field coverage test must include inactive content. A project grows by the size of its versions, not of the song: a note takes about 27 bytes in the measured project. Rename or removal of a track applies to its parts. Removing an asset is refused while an inactive version uses it. An earlier KJ refuses the new format.

**Reconsider** if variants of different length are needed, or if stored content makes ordinary edits slower in a large session.
