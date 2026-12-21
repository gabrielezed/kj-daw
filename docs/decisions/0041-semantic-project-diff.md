# ADR-041 | Semantic project comparison

Status: accepted for HISTORY-002 increment 1 under the owner's standing direction to continue planned roadmap work (December 20, 2026). Increment 1 integrated in headless, live and MCP.

**Context.** Checkpoints and variants exist ([ADR-032](0032-checkpoints-and-variants.md), [ADR-037](0037-live-musical-history.md)), but neither a musician nor an agent can ask what changed between two of them, or between a checkpoint and the working music. [History](../specifications/08-version-control.md) already asks for a semantic diff keyed by entity ID and field, with structural changes, asset digests and opaque plug-in state compared by identity. Combination (three-way integration) needs that diff first.

**Decision.** Add a read-only semantic comparison in the `project` module.

- **Entities and fields.** A fixed extractor turns a project into entities keyed by kind and stable ID (`track:86`, `note:12`, `track:86/slot:2`, `master/automation:0:gain`) with named fields in the public read vocabulary (camelCase). It covers project metadata, tempo and meter points, assets (by digest and metadata, never samples), sources, notes, tracks (mix, routing, hierarchy, order, instrument), clips, audio items and their takes, patterns, lanes, placements, groups, inserts on tracks, groups and master, and automation lanes with one field per breakpoint tick. Generic device state is compared field by field for typed parameters and audio bindings; opaque plug-in state only by size and a 64-bit content hash. No identity is derived from array positions; order is an explicit `position` field where it is musical.
- **Changes.** Comparing A with B lists entities added, removed or changed, each changed entity with its fields' before and after values as JSON. A summary counts changes by kind. Output is ordered by kind and ID and capped at 4096 entities, with the summary always complete.
- **Surfaces.** `kj-headless diff PROJECT_A PROJECT_B` compares two files (checkpoints are opened as files with `open-version`). The history operation `compare` (fields `checkpoint:digest against:target`, where the target is a checkpoint or `working`) gives live clients and MCP `kj_history` the same read-only comparison under `history.read`.
- **Not in increment 1.** Three-way combination, conflict resolution and applying a diff as a transaction. They will compose existing commands so undo and validation stay shared.

**Alternatives.** Diffing the persistence text was rejected: its fields are positional and format-versioned, so results would change with migrations. Building the diff from the live JSON reads was rejected: those live in the desktop adapter and are paged; the core extractor can later back them.

**Consequences.** A new field in the model must be added to the extractor with a test, like format and validation changes. Values are exact (ticks, centi-dB, permille, normalized parameter values), so no tolerance is needed.

**Reconsider** when three-way combination lands, or if the read model moves into core and can replace the extractor.
