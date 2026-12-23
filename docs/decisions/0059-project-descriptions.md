# ADR-059 | Project descriptions and names inside a batch

Status: accepted. The owner decided on December 23, 2026 that what a description does not mention stays intact, that deletion is explicit, and that provisional names such as `$lead` are included ([#83](https://github.com/gabrielezed/kj-daw/issues/83)).

**Context.** To rebuild a mix, an agent removed and recreated tracks, groups and inserts. That exhausted undo and left a duplicate compressor on the master. It also needed one commit for each new track, because it learned the ID only from the receipt.

**Decision.**

- A description is a JSON document with `groups`, `tracks` and `master`. It covers the mix: tracks and their hierarchy, instruments and parameters, inserts, sidechain keys, sends, outputs, levels and automation lanes. Clips, notes and audio items keep their own operations. The [format](../engineering/project-descriptions.md) uses the units of the operations.
- KJ answers with the fewest public operations that reach the description. Each candidate operation runs on a scratch copy through the same commands and stays only if it changes something, so a repeated description yields nothing and one changed parameter yields one operation.
- What is left out stays as it is, down to a single field. Only `"remove": true` deletes, and repeating a removal does nothing. The answer lists what the description did not mention, so a leftover insert is visible.
- Entities match by ID or by name, inserts by ID or by type in chain order. An ambiguous name is an error. Listed inserts take the listed order. Tracks do not move, because an incomplete list says nothing about their order.
- `project.plan` returns the operations without writing. `project.apply` commits them as one edit and one undo step, which may exceed the 64 operations of a live transaction. The headless command is `plan`.
- In any batch, `$lead = tracks.add "Lead"` names what a command creates, and later ID fields take `$lead`. The type of the field picks the ID, so one name serves a clip and its source. KJ replaces names with IDs before the edit, so projects and history never hold them.

**Alternatives.** Comparing the project with a second project built from the document would reuse the [three-way combination](0042-three-way-combination.md), but a partial document has no complete second project. Treating the document as complete would delete whatever an agent forgot to list. Resolving names in the MCP worker would need a commit for each name.

**Consequences.** Planning tries operations one by one, which took 0.2 s for 160 operations on 20 tracks and 4,800 notes in a debug build. A group cannot be renamed, because no operation does it. A description holds at most 64 KiB and one application at most 1,024 operations.

**Reconsider** if agents need to describe the arrangement as well, or when SCRIPT-001 offers loops over the same operations.
