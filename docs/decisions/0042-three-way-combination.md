# ADR-042 | Three-way combination as a proposed transaction

Status: proposed for HISTORY-002 increment 2 (December 20, 2026).

**Context.** [ADR-041](0041-semantic-project-diff.md) lists what changed between two projects by entity and field. Musicians and agents also need to bring the work of one variant into another: keep the bass line from variant A and the arrangement from variant B. [History](../specifications/08-version-control.md) asks that equal after-values converge, disjoint field edits combine when invariants hold, and competing values or delete/edit pairs need resolution. The [universal API](../specifications/05-universal-api.md) requires one write path with preview, atomic commit and shared undo.

**Decision.** Combination produces an ordinary transaction; it never writes by itself.

- **Inputs.** A base checkpoint (the common ancestor, chosen by the caller; checkpoint parents are offered as a hint), the working revision ("ours") and a checkpoint to bring in ("theirs").
- **Three-way rule per entity and field.** From the ADR-041 diffs base to ours and base to theirs: a field changed only by theirs is taken; changed only by ours, or equally by both, is kept; changed differently by both is a conflict. An entity removed by one side and edited by the other is a conflict. Entities added by theirs are added.
- **Output is a plan, not a write.** The history operation `combine` (read-only, `history.read`) returns the public operations, in discovery vocabulary, that apply the taken changes to the working music, plus the list of conflicts with base, ours and theirs values, plus changes it cannot express as operations. The caller previews and commits the operations through the normal transaction path (`kj_preview_transaction`, `kj_commit_transaction`), so validation, atomicity, undo and redo are shared. A conflict is resolved by the caller choosing a side; choosing theirs is done by passing the conflict keys in `take`, which adds their operations to the plan.
- **Created entities.** The plan is pinned to the working revision. It is built by applying each step to a scratch copy of the working project through the same commands, so IDs that a step creates (a source, a clip) are known and later steps (its notes) refer to them; committing at that revision allocates the same IDs. The plan maps each added entity of theirs to its new ID.
- **Coverage, increment 2.** Notes, clips, sources, track mix and routing, tempo and meter points, automation breakpoints, device and insert parameters, pattern placements. Other entity kinds (assets, audio items, pattern lanes, opaque plug-in state, insert chains reordering) are reported as `unsupported` changes for manual handling until extended.
- **Headless.** `kj-headless combine BASE OURS THEIRS [--take KEYS]` prints the same plan, and `apply` commits a plan batch.

**Alternatives.** Writing a merged project file directly was rejected: it bypasses validation, undo and the live writer, and it would make the desktop and agents disagree. Automatic conflict policies (always ours or always theirs) were rejected as defaults because they silently drop musical work; callers can still pass every conflict key in `take`.

**Consequences.** Every combinable field needs a mapping to a public operation, tested against the extractor so a new model field is either mapped or reported as unsupported. Plans are bounded like batches; a plan larger than one batch is returned in ordered chunks that must be committed in order against successive revisions.

**Reconsider** if agents need to combine at finer grain than field (for example, merging two edits of the same note), or when SCRIPT-001 lets combinations run as scripts.
