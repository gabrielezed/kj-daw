# ADR-129: Two mixes are rendered and then heard side by side

- **Status:** Proposed, in development for VARIANT-004 (#287 A)
- **Scope:** Comparing two versions of a song while listening

## Context

A switch between two sounds in the open session starts the plug-ins that differ, so what is heard changes for reasons that have nothing to do with the mix. The louder of two mixes also seems the better one. An engineer needs both at the same place, at once and at the same loudness ([specification](../specifications/19-variants-and-history.md#mixing-and-mastering)).

## Decision

1. KJ renders the whole mix of both versions in the background, one after the other, over the time selection or the whole song. Both keep their tails. The second version comes from a preview of the operation that would choose it, so nothing is committed.
2. The transport then plays a **listening project**: the tempo and meter maps of the song and two audio tracks, each with one render and no effects. The version that is not heard is muted. The two states differ in mute and gain only, so the transport keeps its schedule and changes at the same sample, with the ramp of any mixer edit. No other path to the audio thread exists.
3. **Level Match** is on by default. It lowers the louder render by the difference in integrated loudness (ITU-R BS.1770-4) and never raises the other. A render above full scale is measured whole. A mix without a measurable loudness stays as it is.
4. It is a listening state, like Solo and holding O. The project, its revision, undo and what agents read do not change. After an edit the renders are marked as old and still play until the musician renders again. "Use" chooses the version that is heard, with the public operation, as one undo step.
5. The renders live in memory under the audio memory budget. KJ refuses a comparison that does not fit and writes no file.

## Consequences

- A comparison works for the whole mix, for one channel and for a variant of a part, because it takes any operation that chooses a version.
- The plug-ins of the song stop while the renders play and start again afterwards.
- A plug-in with random movement does not render the same twice, so the comparison is then between two performances.
- While comparing, faders are not heard. Holding O is refused, and recording ends the comparison.
- Agents compare the same versions with `render.submit` of a candidate that chooses a sound, and with the comparison of `analysis.submit`. The listening state itself is a [justified exception](../specifications/05-universal-api.md#full-api-coverage-invariant).
- Several versions in one render, sending a change to other versions and Keep Audio follow in #287 B, C and D.

## Alternatives considered

- **Switching live.** Plug-ins restart, delays differ and a heavy mix cannot run twice.
- **Running both mixes at once and muting one.** It doubles the load and the number of plug-in processes.
- **A player of its own for the renders.** It would repeat the clock, the ramps, the device handling and the transport for one feature.
