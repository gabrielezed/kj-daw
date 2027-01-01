# ADR-135: Variants of a section and of its patterns

- **Status:** Proposed, in development for VARIANT-001 (#283 D) and VARIANT-002 (#281 C)
- **Scope:** A second Drop over all tracks, without a copy of the song

## Context

[ADR-118](0118-variants-of-parts.md) gave each track variants over a range, and left sections and patterns open. An idea for a Drop rarely stays on one track. A pattern plays several tracks at once, so it cannot belong to the variant of one of them.

## Decision

1. **A section has no variants of its own.** `variants.try` and `variants.select` over `all` take every track and the row of patterns in one range. The parts, the names and the undo are those of ADR-118, and a section marker is only a shortcut to the range. Moving or resizing it moves no variant.
2. **The pattern placements are a row with parts, under track ID 0.** A version holds which patterns start in its range. A pattern is never cut: like an item, it belongs to the part in which it starts and may sound past the end.
3. **A new variant gets its own copy of the patterns that it plays**, named after both, such as "Beat (Drop 2)". Placements that shared a pattern share the copy. Otherwise an edit in the Channel Rack would silently change Original, which clips already avoid. The placement keeps its ID in every version.
4. **The section shows the variants that several rows have.** A variant of the bass alone stays on the bass. When the pieces play different ones the section says Mix.
5. **The tracks do not repeat it.** While the section plays one variant, only its header shows a switch. In a mix each part with something in it shows what it plays.
6. **The first alternative of the section Drop is called "Drop 2".** Any other name can be given.

## Consequences

- Project format 40 allows `pattern-placement` records in a version of the row.
- A pattern that a waiting version uses cannot be removed, and the error says why. After a variant is removed its patterns stay in the list, as they do when a placement is removed.
- The Channel Rack follows the switch when it shows a pattern of the range.
- A track that is added later has no part there. It plays the same in every version until the section is tried again.
- Tempo, meter, effects and fader moves do not change with a section. The first two belong to a song variant, the others to the sound of a channel.

## Alternatives considered

- **A stored section object that owns variants.** It would need rules for moving, resizing and overlapping sections, and a second way to choose.
- **Sharing the patterns between versions.** It keeps the list short, and the first edit breaks the promise that Original stays.
- **Hiding the copies inside the variant**, like the MIDI sources of clips. The Channel Rack, the pattern list and every pattern operation would need to know variants.
