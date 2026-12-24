# ADR-070 | Exports follow audible effect tails

Status: proposed, implemented for [#186](https://github.com/gabrielezed/kj-daw/issues/186). Extends [ADR-061](0061-render-options.md).

**Context.** A path of effects adds at most ten seconds to an arrangement, because hosted plug-ins often declare an infinite tail. A long reverb or echo that sounded beyond that was cut in the file, and neither the Render window nor the musician's file said so.

**Decision.**

- **The sound decides, not the declaration.** When the declared tails reach ten seconds, an export that keeps its tail goes on while the mix is audible, up to 60 seconds after the end. Shorter tails keep their exact declared length, so those files have the same bytes as before.
- **Silence ends the tail.** Five seconds without a sample above the threshold end the search, which spans the gap between slow echoes. The file then ends 250 ms after the last audible sample, never before the ten seconds `full` always kept. The threshold is the chosen one for `trim` and −96 dBFS for the others.
- **A cut is announced.** `effectTailTruncated` is true only when the effects still sounded where the file ends. The Render window says it, and `--report`, `export.wav` status and `kj_files_status` carry it.
- **Only streamed exports.** Playback, analysis and retained renders keep the ten second bound, since they reserve memory or work in advance.

The usual duration, work and RIFF limits still apply and can shorten the 60 seconds.

**Alternatives.** Raising the declared cap makes every project with a plug-in of infinite tail export a minute of silence. A fade at the cut hides the problem. Asking for a tail length moves the search to the musician.

**Consequences.** The length is known only at the end, so the staging file is planned at its longest and shortened. An effect that never fades, such as a self-oscillating delay, exports 60 seconds and the warning.

**Reconsider** when playback needs the same tails, or when stem files (#149) must share one length.

**Evidence.** [Export tests](../../tests/unit/wave_export.cpp) cover a long ring, a sound that never fades and unchanged short tails.
