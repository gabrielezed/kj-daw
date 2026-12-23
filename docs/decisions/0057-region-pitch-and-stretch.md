# ADR-057 | Pitch and length of audio regions

Status: accepted. The owner asked for the independent stretch at once and chose Signalsmith Stretch by ear against Rubber Band R3 on December 23, 2026 ([#40](https://github.com/gabrielezed/kj-daw/issues/40)).

**Context.** A chop could be cut, reversed and faded but not repitched, and a loop recorded at another tempo could not fit the song. Breaks had to be prepared outside KJ.

**Decision.**

- A region gains `stretch`, its played length over its source length in millionths (250000 to 4000000), and `pitch` in cents (-2400 to 2400). `offset` and `frames` stay a source window. Fades and every length on the timeline count played frames at the asset's rate.
- `audio-regions.set-time-pitch` sets both. `audio-regions.set-speed` sets the pitch and the length that tape would give it. When the two values match a tape within one cent, KJ resamples with a windowed sinc and nothing is analysed.
- Otherwise the audio is prepared before playback, never in the callback, and cached by asset, window and values. The cache keeps up to 256 MiB beyond what the current plans play. Playback, export, analysis and glue read the same prepared audio.
- The pitch does not use the library's own shift, which detuned notes near 80 to 110 Hz by up to 22 cents in our measurements. KJ stretches by the pitch as well and resamples the result back, which measured exact up to 2x and within three cents at 3x.
- The library is vendored, unmodified, and included by one file, so it can be replaced.
- Project format 21 appends both values to `region` records that use them.

**Alternatives.** Rubber Band kept drum attacks slightly sharper but is GPL, which would bind any later change of KJ's license. SoundTouch was not compared by ear. Stretching the whole asset once would make splits seamless, but a chop would then carry the smear of the hit before it.

**Consequences.** Each region is stretched on its own, so splitting a stretched sustained sound can be heard at the cut; a short crossfade hides it. Drum attacks soften when stretched, and Tape avoids that. Lengths are in frames and do not follow a later tempo change. Alternate takes share the item's values.

**Reconsider** when items should follow the tempo map, or when a mode that keeps drum attacks intact is needed.
