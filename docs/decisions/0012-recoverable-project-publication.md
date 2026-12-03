# ADR-012 Recoverable project publication

**Status: implemented for local project files.** See the [recovery contract](../engineering/project-recovery.md) and [Windows verification](../verification/windows-project-recovery.md).

Use a bounded, versioned intent and ready record with one staged candidate, locked by a native handle for the entire writable workspace lifetime. Keep the published document at its existing path for independent readers. Validate and flush the candidate before its ready record is visible. The same-volume move consumes the candidate, so a ready record and the matching target confirm a completed move even after interruption during cleanup. Keep the saved snapshot and offer explicit choices while the complete candidate still exists.

Atomic replacement alone leaves no usable distinction between partially staged and ready work. A database or retained generation tree would introduce another authority and retention policy for the current single-document representation. The sidecar keeps publication state bounded and lets future asset work add an explicit manifest boundary. Semantic history remains separate. Reconsider the approach when multi-file asset publication or verified recovery on additional filesystems is required.
