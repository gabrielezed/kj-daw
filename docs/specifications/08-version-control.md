# Musical version history

The approved direction for variants of parts, the switch in the workspace and a compact store is the [variants specification](19-variants-and-history.md) (proposed, no code).

**Baseline contract for REQ-05.** Undo/redo is linear, in-memory and scoped to a session. Project files retain the allocator and working state. A switch of variant or the opening of a version on the desktop is one undo step in the same session ([ADR-120](../decisions/0120-song-switch-in-the-open-session.md)). Reopening can restore the newest 32 entries in each direction when the saved document matches the undo index. `Revision` is an optimistic-concurrency generation in the process.

**Phase 1 (implemented).** [ADR-032](../decisions/0032-checkpoints-and-variants.md) stores whole-project checkpoints with SHA-256 identities, parents and provenance, and named variants with movable heads, in `PROJECT.kj.kj-history`. The desktop preserves the working state before leaving it. A new variant branches from the open checkpoint or current head and records the working state.

**Semantic comparison** is implemented by [ADR-041](../decisions/0041-semantic-project-diff.md): `kj-headless diff` for files and the read-only history operation `compare` (fields `checkpoint` and `against`, a checkpoint or `working`, under `history.read`) for live clients and `kj_history`. **Combination** follows [ADR-042](../decisions/0042-three-way-combination.md): `kj-headless combine BASE OURS THEIRS` and the read-only history operation `combine` (fields `checkpoint` for the base, `theirs`, and `take`, the conflict keys to resolve for theirs) return ordered operation batches, conflicts and unsupported changes; the caller commits the batches through the normal transaction path. **Proposed persistent contract.** A checkpoint identifies immutable content, parent revisions and provenance. A variant owns a mutable head reference. Draft edits run against a stated base. A semantic diff is keyed by entity ID and field, with explicit structural changes, dependency order and asset digests. In three-way integration, equal after-values converge; edits to disjoint fields can combine when invariants still hold; competing values or delete/edit conflicts require resolution. Opaque plugin state admits identity/hash comparison and replacement, with field-level diff only when the plugin exposes stable semantics. An update publishes a new checkpoint before moving a head. Record actor, source base, operation descriptors, optional script hash, runtime version and seed. Retain protected checkpoints and assets reachable from variants.

Acceptance covers divergent copies, delete/edit, move/rename, plugin state conflicts and selective integration with dependent objects. Choose branch-safe identity and storage model before exposing cross-copy integration.

## Live musical history v1

[ADR-037](../decisions/0037-live-musical-history.md) extends API 1 and live protocol 1 without adding project commands to the routing profile. A saved project and its exclusive writer are required. The session, grant and working revision must still match. Use `history.discover` or `kj_history` with only `session` to obtain the permitted operations, typed field order and limits. Read `context` with `base`. For every subsequent call pass the same working base and its context `token` plus `fields`. Refresh context after changes. Never concatenate pages from different bases or tokens.

| Action | Fields | Scope | Result |
| --- | --- | --- | --- |
| context | none | history.read | Revision, generation, token, activeVariant, head, openedFrom, workingSnapshot, dirty and busy. Empty references mean absent. The first checkpoint initializes Main. |
| checkpoints, variants | offset, limit | history.read | Zero-based pages of 1–128 entries with total and nextOffset. Checkpoints sort by UTC milliseconds then ID. Variant rows give name, head and active status. |
| inspect | checkpoint | history.read | Record ID, parent IDs, snapshot digest, name, author, createdUtcMs, project name, track and asset counts, media availability. |
| checkpoint | name | history.checkpoint | Persist the working revision on the current line. Identical head content reuses its ID. No project save. |
| create | name | history.manage | Create and activate a reference at the protected open checkpoint or head. Keep working session and undo. |
| rename | name, to | history.manage | Replace its unique reference key, retaining head and active status. |
| remove | name | history.manage | Drop an inactive reference only. Keep every checkpoint and asset. |
| select | name | history.restore | Open the named head and make its line active. |
| open | checkpoint | history.restore | Open as working music while retaining the active variant. Use create to branch before editing. |

Names are 1–160 UTF-8 bytes without controls. IDs and tokens are 64 lowercase hex characters. Limits are 4,096 checkpoints and 64 variants. A token covers references and the workspace epoch, including a change of writer. It conveys no authority. All history access requires `project.read` and `history.read`. Replacement also requires `project.write`. No path, external plug-in admission or arbitrary author is accepted.

`writer_required` requests a local save with writer ownership. `checkpoint_required` means the live state differs from the protected checkpoint or has none. `conflict` covers stale revisions or tokens, active removal, name collisions, disk changes and editor synchronization. `busy` covers pending desktop work. `missing` covers absent targets or required media. `invalid`, `format`, `limit`, `io` and `permission` distinguish other failures. Rejected requests leave working music and references unchanged. A lost response requires inspection before retry. Undo or redo of a step that changed the variant needs `history.restore`.

This section is about live clients. On the desktop the same actions keep the session, playback and grants (ADR-120).

Open and select return `sessionEnded` and reset the working revision to zero in a new generation. Prior grants, audio jobs and undo cannot cross it. Transport resets, the saved baseline stays attached and different music is dirty. Reconnect and request consent. File reopen restores the last local save and reads durable heads independently. Checkpointing alone never overwrites that file.

Use `kj_query` with `checkpoint` and the current base for project pages including MIDI, routing, resources, timing maps and automation. Selection, plug-in inventory, computed timing position and live meters are workspace observations. `kj_render_audio` can take the same checkpoint and optional edit batch. Its immutable source reports the working base and checkpoint ID, plus a separate candidate ID for hypothetical edits. No committed revision is invented for historical music. Render and analysis use existing scoped jobs. Candidate edits require `project.write`. See [verification](../verification/windows-musical-history.md).
