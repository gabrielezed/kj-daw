# ADR-032 | Checkpoints and variants beside the project

Status: phases 1 and 2 implemented on `claude/project-thread-olyh7a` for HISTORY-001, pending owner review. [ADR-119](0119-compact-history.md) replaces the files described here; KJ still reads and converts them.

**Owner direction.** On December 19, 2026 the owner asked to start the git-like musical versioning from the [Project Vision](../reference/DAW_Project_Vision.md) (section 7, "Git senza Git") and asked how it relates to a cache of performed operations.

**Decision.** Phase 1 stores whole-project checkpoints and named variants in the sibling directory `PROJECT.kj.kj-history`, next to `.kj-assets` and `.kj-recovery`:

- `objects/SHA256` holds a project document written by the current format. It is content-addressed and immutable.
- `checkpoints/ID` holds a `KJ-CHECKPOINT 1` record: snapshot digest, zero to two parents, creation time in UTC milliseconds, author and name. The ID is the SHA-256 of the record, so independent copies of a history can be compared later without shared counters.
- `variants` holds `KJ-VARIANTS 1`, the current variant and each variant's head, ending with a SHA-256 check line. It is replaced by a flushed staging file and a same-volume move.

`ProjectStorage` owns the operations because it already holds the writer lock and publishes managed audio. A checkpoint first publishes any unsaved audio objects, then the document, then the record, and moves the head last. An unchanged project returns the existing head. Opening a version decodes and validates the document, checks its digest and resolves audio from `.kj-assets`. A first history starts with the variant `Main`. Removing a variant removes only its reference. No checkpoint, document or audio object is deleted. Limits are 4,096 checkpoints, 64 variants and 160-byte names.

The desktop never discards work. Opening a version, switching variant and creating a variant first checkpoint the working state, which since [ADR-138](0138-moments-that-kj-keeps.md) is a moment without a name. An opened version replaces the working project as unsaved changes while the workspace stays attached to the file. A new variant continues from the version that is open, or from the current head. `kj-headless` exposes `versions`, `checkpoint`, `restore-version`, `open-version` and `variant`.

**Phase 2 (implemented): undo that survives reopening.** A save also writes `undo`: the digest of the saved document and the digests of up to 32 undo and 32 redo entries, oldest first, stored as objects. Audio used only by an entry is published too. Opening the project reinstalls them while the saved file still has that digest; a file saved elsewhere opens without them. A failure to write them never fails the save.

**Relation to an operation log.** Linear undo stays in memory and per session. A future phase may record the typed operations between two checkpoints. That gives undo that survives reopening, the ability to revert one agent session, and provenance (actor, base, operation descriptors, script hash, seed). The semantic diff and three-way combination of [version history](../specifications/08-version-control.md) build on both. Snapshots come first because they restore plug-in state and audio exactly, without replaying operations across format or provider changes.

**Alternatives.** Embedding Git would expose its vocabulary and file-level merges, which the vision rules out. An operation log without snapshots would make every restore depend on replaying the full history with identical providers. Storing versions inside the `.kj` file would rewrite the whole history on every save and make recovery larger.

**Consequences.** Copy the `.kj-history` directory with the project to keep its versions. Save As starts a new history at the destination. Stored documents use the format current when each checkpoint was made. Reading an older one uses the normal migration. There is no garbage collection yet. [ADR-037](0037-live-musical-history.md) adds live and MCP access. Semantic comparison, combining variants and per-element versions remain open.
