# Musical version history

**Baseline contract for REQ-05.** Undo/redo is linear, in-memory and scoped to a session. Project files retain the allocator and working state. Reopening starts fresh history. `Revision` is an optimistic-concurrency generation in the process.

**Phase 1 (implemented).** [ADR-032](../decisions/0032-checkpoints-and-variants.md) stores whole-project checkpoints with SHA-256 identities, parents and provenance, and named variants with movable heads, in `PROJECT.kj.kj-history`. Opening a version, switching and branching first checkpoint the working state.

**Proposed persistent contract.** A checkpoint identifies immutable content, parent revisions and provenance. A variant owns a mutable head reference. Draft edits run against a stated base. A semantic diff is keyed by entity ID and field, with explicit structural changes, dependency order and asset digests. In three-way integration, equal after-values converge; edits to disjoint fields can combine when invariants still hold; competing values or delete/edit conflicts require resolution. Opaque plugin state admits identity/hash comparison and replacement, with field-level diff only when the plugin exposes stable semantics. An update publishes a new checkpoint before moving a head. Record actor, source base, operation descriptors, optional script hash, runtime version and seed. Retain protected checkpoints and assets reachable from variants.

Acceptance covers divergent copies, delete/edit, move/rename, plugin state conflicts and selective integration with dependent objects. Choose branch-safe identity and storage model before exposing cross-copy integration.
