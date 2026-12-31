# ADR-137: Show what is in use, and keep the rest one step away

- **Status:** Proposed, in development for UX-011 (#328)
- **Scope:** The mixer strips and the start of variants. Other parts of the window follow only after the owner has tried this

## Context

The owner found the window too full. In a project of twelve channels the mixer showed about 200 elements, most of them repeating a usual value: FX without effects, Output Master, a dark polarity lamp, "C" and "-inf dB". Every strip, track, section and the project name also had a small `+` to try a variant. The owner asked to hide functions while keeping them easy to reach, and proposed that a track opens a window with all its parameters while the mixer shows a sensible selection.

## Decision

1. **A control is always visible for one of two reasons:** it is used all the time, or its state differs from the usual one. A setting that changes the sound is never hidden.
2. **The rest returns in the same place** while the mouse is over the strip, on the selected strip and on one with keyboard focus. Nothing moves when it does.
3. **View > Always Show in Mixer pins a hidden control.** The choice is a preference of the computer and not part of the project.
4. **No `+` for variants.** The switch appears with the second version. V, the right-click menus and File > New Variant of the Song start one.
5. **The Channel window shows every setting of one channel**: the complete strip, output, sends and FX chain. It is made of the same components as the mixer, stays on its channel and needs no new public operation.

## Consequences

- Hiding a control removes no function, so the API and the project format do not change.
- A new control on a strip has to say what its usual state is.
- Touch screens have no hover. There, select the strip or pin the control.
- V is harder to discover than a `+`. The menus name it.

## Alternatives considered

- **Show and hide whole sections of the mixer by hand**, as other DAWs do. It hides an active send or effect as easily as an empty one.
- **A simple and an expert mode.** Each function would need a side, and the musician has to change mode for one control.
- **A `+` only under the mouse.** It keeps a mark whose meaning the owner did not find clear.
