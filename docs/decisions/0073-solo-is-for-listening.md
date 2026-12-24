# ADR-073 | Solo is for listening, and conflicts say what changed

Status: proposed, implemented for [#151](https://github.com/gabrielezed/kj-daw/issues/151). The owner started the work; the three defaults below follow the suggestions in the issue and await the owner's confirmation.

**Context.** A musician solos tracks while an agent works. Each click was a project edit, so the agent's paged read or commit failed with `conflict`, and it read the whole project again to find that only Solo had moved. Solo also added undo steps, marked the project as changed and silently shaped exports.

**Decision.**

- **Solo is listening state.** `Track::mix.solo` stays in the model and in the file, so every reader and format is unchanged. `Session` treats two projects that differ only in Solo as the same revision: such a commit publishes at once, keeps the revision, undo and redo, and reports `soloChanged` with `changed: false`. Undo and redo carry the current Solo over. A batch that also edits music is one revision and one undo step.
- **Mute stays an edit.** A muted track is often part of the song.
- **Saved, never unsaved.** A save stores Solo and reopening restores it, but Solo alone does not mark the project as changed. Checkpoints hold no Solo, comparisons and combinations do not see it, and opening a version keeps what the musician was listening to.
- **Exports and measurements hear the music.** WAV exports, agent renders, track tables, fit advice and `kj-headless analyze` ignore Solo. `WaveExportOptions::solo` applies it: **SOLO ONLY** in the Render window, `render --solo` and `solo` in `export.wav`. A candidate render follows the Solo switches that its own batch turns on.
- **What changed.** A session keeps its last 64 revisions, mostly shared with undo, within the undo memory budget. `project.changes` compares one of them with the present, using the entities and fields of [ADR-041](0041-semantic-project-diff.md), in pages of up to 128 entities with 32 fields each. A live `conflict` about a base carries the first 16 entities with 8 fields each in `details.changes`. An older revision answers `available: false`: read the project again.

**Alternatives.** Solo outside the model would need its own storage, reads and playback path for the same result. Rebasing an agent's commit automatically would hide musical conflicts. Ignoring Mute in conflicts would let an agent work on a song that no longer exists.

**Consequences.** One revision can have several Solo states, so a page of tracks can show a Solo that a previous page did not. `session.describe` lists `soloTracks`. A checkpoint made before this change may hold Solo and then compares as unsaved once. Code that renders a soloed candidate through `export_wave` must set the option.

**Reconsider** when the musician wants a mute only for listening, or when clients need events instead of polling.
