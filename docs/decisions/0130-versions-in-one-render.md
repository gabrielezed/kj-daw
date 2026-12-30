# ADR-130: Several versions leave in one render

- **Status:** Proposed, in development for VARIANT-004 (#287 B)
- **Scope:** Delivering several variants of a song as audio files

## Context

A mix is often delivered in several versions: the main mix, a vocal up, an instrumental, two masters. Rendering them by hand means choosing each variant, typing a name and repeating the settings, and one mistake delivers the wrong file ([specification](../specifications/19-variants-and-history.md#mixing-and-mastering)).

## Decision

1. **A version is the song with one variant wherever a sound or a part has it.** The rest stays as it plays now. This covers a whole mix, a master alone and a variant of a track with one rule. Original stands for the sounds, and for the parts in a song whose sounds have no variants, so that delivering mixes does not take back a chosen take.
2. **Each version is made by the public operations** `variants.select-sound` and `variants.select`, applied to a private copy. The project, its revision and undo do not change.
3. **Each file is what its own render would write**, with the same range, format and tail, and with loudness, true peak and clipping measured for each. The files do not share one length, because each keeps its own tail.
4. **All files or none.** They go into a new folder that appears when all of them are complete, as for separate tracks ([ADR-074](0074-separate-track-files.md)). A file is named after the song and the variant. Equal names get a number.
5. **The suggestion is every whole mix that is not put away.** Without two of them it is every variant that is not put away. The musician can choose others.
6. **Every surface.** The Render window has VERSIONS as its source, `kj-headless render --versions`, the live method `export.versions` and `kj_export_versions` do the same. A live client waits for one confirmation, which names the versions.

## Consequences

- One render runs after the other, so the time is that of the single renders. A project with plug-ins needs processes for one version at a time.
- Mute is not part of a sound. An instrumental is a variant of the vocal track without its items, or a mix with the vocal fader down.
- Song variants, which are whole projects in the history, are not in the list. Open one to render it.
- At most 64 versions in one render.

## Alternatives considered

- **Rendering all versions at once.** It multiplies the load and the plug-in processes, and shortens nothing on a busy machine.
- **Combinations, such as every mix with every master.** The list grows fast and few of them are wanted. A combination can be kept as a mix of its own.
- **A word in `export.wav`.** Its answer describes one file, and an older client would read it wrongly.
