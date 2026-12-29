# ADR-120 | A song switch in the open session

Status: implemented for HISTORY-006 on the desktop and for live clients. Implements a part of the [variants specification](../specifications/19-variants-and-history.md). Replaces the session boundary of [ADR-037](0037-live-musical-history.md).

**Context.** Selecting a variant or opening a version started a new session: playback returned to zero, undo was empty and agents had to ask for access again. Trying another version cost more than it gave.

**Decision.**

- **One step.** `Session::replace` puts the other music in place as one undo step with a name. It validates like an edit and either completes or changes nothing. The workspace keeps its session, selection, transport and grants.
- **Undo also returns to the variant.** The step carries where its music came from: the variant, its checkpoint and the older version that was open. Undo and redo select that variant before they install the music. When either part fails, both stay as they were. A renamed variant is followed. A removed one comes back at its checkpoint.
- **IDs stay unique.** The ID counters rise to the highest of both versions and never go back. Two equal pieces of music can therefore differ in their counters, so `ProjectStorage::holds` and the check for an unchanged checkpoint ignore them. A snapshot ID still covers the exact document.
- **Saved undo stops at the switch.** The undo file knows nothing about variants. Only the steps of the open variant are saved with the project. The others last as long as the session. Save As forgets the variants of the first file and keeps the steps.
- **Agents.** The document is the one that the musician approved, so a desktop switch keeps grants. The base revision becomes stale as with any edit, and the history token changes. An agent needs `history.restore` to undo or redo a step that changes the variant, so `project.write` alone still cannot move it.
- **Recording** has to stop first.

**Consequences.** Live `select` and `open` use the same step since history version 2. `sessionEnded` is gone, and the worker refuses a desktop with another history version. The plug-ins that the other version needs load as after a desktop switch. The recovery of an autosave also keeps its new session. Notes that are sounding go on in the new version ([ADR-122](0122-a-version-takes-over-while-it-plays.md), with plug-ins [ADR-123](0123-plug-ins-keep-held-notes.md)). Undo holds the documents of both versions, within the limits of the history. Recordings that both hold stay in memory once. Consecutive switches are separate steps for now.

**Alternatives.** A new session that copies undo, transport and grants would need every owner of a session to follow the change. Saving the variant in each undo file entry would change a format that ADR-119 replaces.
