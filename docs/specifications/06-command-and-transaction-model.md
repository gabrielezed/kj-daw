# Commands and transactions

**Baseline contract for REQ-03.** A session starts at revision 0. Check the caller's base under the session mutex, then apply at most 1,024 ordered commands on an isolated copy. Entity resolution is evaluated at each step. Structural invariants are checked on the complete candidate. A later operation may repair an intermediate state before publication. Validation failures retain state, history, revision and allocator. Preview returns the candidate revision and IDs without publishing. A changed commit publishes once, increments the working revision, retains the prior snapshot for undo, and clears redo. A no-op keeps the revision and history. The history limit is 32 entries in each direction. The [live gateway](../engineering/live-protocol.md) also bounds commands and created IDs per batch.

Stale bases produce `conflict`, unresolved references `missing`, and an unavailable undo/redo step `history`. Undo and redo publish new working generations. Their snapshots retain the current entity allocator watermark so committed IDs cannot be recycled. Immutable snapshots can outlive the session's current generation.

**Proposed contract.** Durable semantic events will carry project and revision identity plus changed fields and actor provenance. Publish only after commit. Export, plugin installation and other external effects use independent staged jobs with explicit cancellation and publish rules. A stale base is never silently rebased. Later selective merges must validate dependent edits and return conflicts with affected IDs.

Verify invalid middle command, stale concurrent writers, exact rollback, stable snapshots, undo/redo after moves and removal, and allocator non-reuse.
