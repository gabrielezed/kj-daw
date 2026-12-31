# ADR-137: Combination inside versions

- **Status:** Proposed, in development for VARIANT-001 (#283 E)
- **Scope:** Three-way combination of songs whose tracks, sections or sounds have versions

## Context

[ADR-042](0042-three-way-combination.md) combines two songs entity by entity and answers with public operations. Those edit what plays. The content of a version that waits was compared as one value and reported as unsupported, so the most valuable work of a variant was left out. Songs that played different versions were worse: the notes of one version were compared with those of another.

## Decision

1. **The same version plays in the songs that are compared.** Combination first compares with Original everywhere, then once for each version that theirs changed. Each comparison uses the rules and operations of ADR-042.
2. **The plan stays a list of public operations.** `variants.select` and `variants.select-sound` let a version play before its edits. At the end every place plays what ours had chosen. Without versions the plan is what it was.
3. **A new version of theirs arrives as theirs made it.** `variants.try` copies Original of ours, and what theirs did to its own copy of Original follows. Where ours edited the same note of Original, the new version takes that of theirs, since ours has no work of its own there. Plug-in state that no operation can write stays that of Original in ours, and the plan reports it.
4. **Conflicts name the version.** `variant:3/note:12` is a note inside version 3, and `take` accepts that key. A version that one side removed and the other changed is the conflict `variant:3`.
5. **What plays is a value like others.** Where only theirs chose another version, the plan chooses it. Two different choices are a conflict of `variantPart` or `variantSound`, field `active`.
6. **Kept audio** comes along when ours has the recording ([ADR-134](0134-keep-the-audio-of-a-version.md)).
7. **Points of a lane are combined one by one**, in every version. Before, a lane that both sides had changed at different points took all of theirs without a word.

## Consequences

- An edit that theirs made to Original goes to Original of ours, also while ours plays another version.
- A source that clips of two versions shared can become a copy in each. It sounds the same.
- When theirs divided the place of a version and then added a clip across the new edge, the edge cuts that clip in ours. The part after the edge then belongs to one version.
- Cost grows with the number of versions that theirs changed. Those that nobody touched are only compared.
- Automation of an instrument that belongs to a third version, waiting in both a part and a sound, is reported and not combined.
- Tests found a fault of ADR-118: a version could wake linked to a source that another version had placed elsewhere, so an edit of one reached the other. It now takes a copy.

## Alternatives considered

- **An operation that writes the stored content of a version.** It needs no choice of what plays, but it would be a second way to write every kind of content, with its own validation, limits and descriptions.
- **Taking a version as a whole.** Two people who correct different notes of the same take would have to choose one.
