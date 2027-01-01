# ADR-136: The versions of a place, side by side

- **Status:** Proposed, in development for VARIANT-002 (#281 D)
- **Scope:** Choosing between versions by what they contain

## Context

The switch of [ADR-118](0118-variants-of-parts.md) says which version plays, and arrows are enough for two. With five, a name says little: takes in other programs fail at this point, because a menu lists file names. The [specification](../specifications/19-variants-and-history.md#the-tray) asks for a tray with a card for each version.

## Decision

1. **A click on the name opens the tray below the arrangement**, in place of a list. Another click closes it. It never opens by itself, so a musician without variants does not meet it.
2. **A card shows what a version contains**: name, color, a picture of the notes and recordings on every track, and the difference from Original in words. A lit lamp marks the one that is heard. A click on the card plays it.
3. **The actions come up on the card under the pointer**: Compare, Rename, Put Away. The color strip opens the colors of items. The other cards stay calm.
4. **PART, TRACK and SECTION widen or narrow the scope** at the same place of the song. The song keeps its switch beside the project name until the History strip.
5. **The words are a read of the project.** `variants.parts` returns them as `fromOriginal`, so an agent tells the musician the same as the desktop. They compare what is heard: song time, pitch, length and velocity of notes, also inside patterns, and recordings with their settings. A copy with new IDs, a split clip, a color or a group is no difference.
6. **Nothing is stored.** The tray reads the project again after each change.

## Consequences

- The list of variants remains under Variants in the menu of a section.
- The mixer keeps its lists, because the sound has no picture that would help to choose.
- **Who made a version and when is not shown yet.** The project does not store it. It comes with the moments of the History strip (#284), which record both.

## Alternatives considered

- **A window.** It covers the music that is being compared.
- **A row for each version inside the track**, like comping lanes. The arrangement grows with every try, and a section would need rows on all tracks.
- **Buttons on every card at all times.** Five cards make fifteen buttons.
