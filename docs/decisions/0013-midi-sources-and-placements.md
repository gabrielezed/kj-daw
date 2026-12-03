# ADR-013 MIDI sources and arrangement placements

**Status: implemented for single-lane MIDI.** See the [pattern contract](../engineering/midi-patterns.md) and [format migration](../engineering/project-formats.md).

Keep ordered, reusable MIDI sources at project level. Keep placement order under each arrangement track and use a typed source reference. The note vector belongs to its source. Pending and committed snapshots use the same structure. The audio edge expands placement occurrences when preparing plans.

Use an independent source allocator to carry every supported legacy track, placement, note ID and watermark forward without changing the order of legacy command allocations. Even a legacy file with an exhausted entity allocator can migrate. Source identity is scoped to the document and its source namespace. Save As copies the snapshot and allocators. Session identity and the project publication lock have separate lifetimes. Document lineage and cross-copy merges are future contracts.

Full-source placements avoid ambiguous trimming and looping. Established placement resizing remains available for an unshared source, and shared resizing is explicit. Automatically collecting unused sources would remove reusable musical material during ordinary arrangement edits. Owners decide when to remove unused sources. Revisit placement ranges when source offsets, repetitions, audio sources or multi-lane patterns have an approved editing contract.
