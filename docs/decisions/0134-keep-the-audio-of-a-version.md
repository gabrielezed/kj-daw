# ADR-134: A version can keep its audio

- **Status:** Proposed, in development for VARIANT-004 (#287 D)
- **Scope:** Hearing an old mix when its plug-ins were updated or removed

## Context

KJ keeps all settings of every version, and refuses a VST3 build other than the one that made them. An updated or missing plug-in can therefore silence a mix that was finished months ago ([specification](../specifications/19-variants-and-history.md#mixing-and-mastering)). Engineers answer by printing: [Pro Tools commits tracks to audio](https://www.soundonsound.com/techniques/pro-tools-archiving-commit-tracks) and keeps the originals inactive beside them.

## Decision

1. **The musician asks for it.** Keep Audio, in the menu of a variant of the sound, renders the whole song in that version. KJ never does it alone, because a song takes tens of megabytes.
2. **The render is an audio asset of the project.** Storage, saving, checks, undo and a place in the Library exist already, and the musician can put it on a track. A record says which version it belongs to and when it was made. A version keeps one audio: keeping it again replaces the first.
3. **It is a picture of a moment.** Later edits do not change or invalidate it. Its date says what it is.
4. **24-bit WAV, or 32-bit float when the mix goes above full scale.** Four minutes in stereo at 48 kHz take about 69 MB.
5. **Listening uses the COMPARE bar of [ADR-129](0129-two-mixes-side-by-side.md).** Listen plays the kept audio at once, without plug-ins. Compare With Now renders the song and puts it beside, with Level Match.
6. **Operations** `variants.keep-audio` and `variants.forget-audio` link an asset to a version. `assets.list` names the versions under `kept`. `bounce.submit` with `keepVariant` renders and links in one edit. The desktop composes the same operations.

## Consequences

- Project format 39 adds the `kept-audio` record.
- Removing the kept audio also removes its asset when nothing else uses it. The file stays on the disk, since undo and older versions of the project can need it, until Clean Up of the [space plan](../specifications/19-variants-and-history.md#space) exists.
- Removing a variant removes its record and leaves the asset in the Library.
- The audio is loaded with the project like a recording, and counts in the same memory budget.
- Combining projects brings kept audio along when the recording is there ([ADR-137](0137-combination-inside-versions.md)).

## Alternatives considered

- **Keeping it for every version by itself.** It fills the disk for mixes that nobody asks for again.
- **Files beside the project.** They get lost when the project moves, and undo does not know them.
- **FLAC.** It would take about half. Recordings of a project are WAV files today, and compression belongs to a later step for all of them.
- **A sign that the mix changed since.** Any edit would light it, and the audio is wanted exactly because the song moved on.
