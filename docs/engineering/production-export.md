# Local production WAV export

## Desktop and headless

Choose **File → Render…** (Ctrl+Alt+R). The window sets the range (whole project, time selection or a named section), the sample format, dither, rate, tail, file name, folder and what happens when the file exists. It shows the expected length and size before the start, names muted and soloed tracks, then shows progress with **Cancel**, and at the end peak, true peak, loudness and clipping with **Show in Folder**. The last settings return the next time.

KJ takes the current immutable musical snapshot, including unsaved edits and available assets, when it starts the export. The window can be closed while it works: the export row shows progress and **Cancel export**. Edits, project replacement and normal transport remain available. Exports keep the admitted source after an edit or project replacement. Closing the application requests cancellation and waits asynchronously for the export to stop or finish publishing. Export never starts playback. For an admitted external instrument, the desktop attempts an editor checkpoint before selecting the immutable revision and catalog. Failed or pending capture blocks publication, and each export prepares its own processors. See [VST3 instrument state and timing](vst3-instruments.md).

```powershell
kj-headless render song.kj song.wav --stereo
kj-headless render song.kj excerpt.wav --stereo --range 30720 76800 --rate 44100 --report
kj-headless render song.kj song.wav --stereo --overwrite --report
kj-headless render song.kj song.wav --stereo --format pcm24 --dither --tail trim --silence-db -72 --keep-both --report --loudness
```

| Option | Meaning |
| --- | --- |
| `--format` | `pcm16` (default), `pcm24` or `float32`. Float files keep samples above full scale. |
| `--solo` | Writes only what Solo leaves audible (**SOLO ONLY** in the window). Otherwise Solo is ignored ([ADR-073](../decisions/0073-solo-is-for-listening.md)). |
| `--only-tracks` | Writes only the listed track IDs using Solo audibility rules (keeping parents, groups, sends and sidechain keys without modifying the project). Mutually exclusive with `--solo` and `--tracks`. |
| `--dither` | Triangular dither with a fixed seed, for integer formats. Equal settings give equal files. |
| `--tail` | `auto` (default) keeps the tail of the whole arrangement and cuts a range at its end. `full` lets what sounds at the end finish. `trim` ends the file 250 ms after the last sample above the threshold, also when that lies before the end of the range. `cut` ends at the range or arrangement end. Effects that ring for more than ten seconds are followed until they fade, up to 60 seconds ([ADR-070](../decisions/0070-audible-effect-tails.md)). |
| `--silence-db` | Trim threshold from -96 to -48 dBFS, -80 by default. |
| `--loudness` | Adds true peak and integrated loudness to `--report`. |
| `--keep-both` | Writes `song 2.wav` when `song.wav` exists. |

These options need `--stereo` (except `--only-tracks`, which works in mono reference renders too). The live `export.wav` method and `kj_export_wav` take the same values (for choosing tracks on an agent render, use `tracks` on `render.submit` / `kj_render_audio`). [ADR-061](../decisions/0061-render-options.md)

The CLI accepts integer rates from 8,000 to 192,000 Hz. The default profile without `--stereo` is the historical mono reference, with its original signal and 120-second and 60-million-note-frame limits. A successful export is silent on stdout by default. `--report` emits one JSON object with renderer identity/version, sample rate, channels, start frame, frame count, duration, scheduled work, over-range counts, format, tail, trimmed frames, peak, clamped samples, effect tail frames, whether an effect was cut while it still sounded, and available memory accounting. Errors go to stderr. Ctrl+C requests cancellation and cancellation exits with status 130.

### Separate tracks

Set **Source** to **Separate tracks** to write tracks and groups to their own files, before effects, after effects or both. The list beside the options shows every track and group: click one to switch its lamp. **Suggested** chooses all tracks and the groups fed only by sends. The files go to a new folder with the chosen name.

```powershell
kj-headless render song.kj stems --stereo --tracks all --effects both --format pcm24 --report
kj-headless render song.kj stems --stereo --tracks 3,5 --effects before --keep-both
```

`--tracks` takes `all` or track and group IDs, `--effects` takes `before`, `after` (default) or `both`. Range, rate, format, dither and tail work as for a mix. `--overwrite` and `--loudness` do not apply. A parent track holds its children, so `all` leaves out parents without material of their own. The report lists the files, the skipped channels and whether the files add up to the mix. [ADR-074](../decisions/0074-separate-track-files.md)

## Timing and storage

The stereo profile is `native-stereo`, version 1. Its frame endpoints use the admitted [exact integrated tempo map](timing-maps.md#numerical-contract). Meter supplies timeline context without changing frame positions. Full output starts at frame zero and ends at the greater of the last placement endpoint and the last prepared sounding endpoint. That includes provider release and one-shot tails and preserves arrangement gaps. The default empty arrangement has zero frames.

The CLI range is `[startTick,endTick)`, starting before the arrangement end and ending up to the end of the bar holding the last element plus 8 trailing bars (`render_trailing_bars`), filled with silence and ringing tails, and at least one frame long after independently flooring each endpoint. Named sections keep their full length (for example, an 8-bar section whose last note ends early writes exact 8 bars), while a section starting at or after the arrangement end is still refused. An intersecting occurrence contributes at its original note-relative offset, including a tail that began in an earlier placement. With the default tail, audio after the exclusive endpoint is clipped. With `full` or `trim`, no note or audio item starts after it, held ones are released there, and automation after it still applies.

The writer computes a complete header from the exact frame count before beginning data writes: 44 bytes for PCM, 58 for float. Trimming, or a tail that fades before the longest length, shortens the staging file and rewrites the header before validation. Left and right samples are little endian and interleaved. The writer streams through a 64 KiB output buffer and verifies the final staging length and header bytes before replacement. Stereo float scratch, interleaved PCM block and mixer scratch occupy 149 KiB on the [retained foundation MSVC x64 build](../verification/windows-retained-processors.md), independently of duration.

| Budget | Local stereo production export |
| --- | --- |
| Output | Two channels, PCM16, PCM24 or 32-bit float, 8–192 kHz, at most 7,200 seconds including a full render's tail |
| RIFF | The file must stay below 4 GiB (`2³² − 1` bytes after the first eight). A frame takes 4, 6 or 8 bytes, so higher rates and depths can hit this bound first. Disk staging needs the size of the untrimmed file in the selected directory. |
| Schedule | Up to 262,144 expanded source placements, expanded notes and sounding prepared occurrences, counted separately. Up to 8,192 sounding tracks and 64 concurrent voices including tails. |
| Work | Up to 4 billion occurrence-frames intersecting the output, including tails. Range renders still prepare the admitted arrangement. With a [retained lane](../decisions/0021-retained-processors.md), charge one frame per lane through the range end and include native work in the discarded prefix. |
| Resources | Snapshot shares immutable project audio with the caller. Exports have no audio limit of their own: recordings fit in the [memory budget](audio-assets.md) or are not loaded, and an export that needs a missing one is refused with the memory needed and available. Provider note payloads have at most 64 inline bytes plus shared references. The current catalog reuses media backing without per-occurrence sample copies. |
| Concurrency | One local export per process and one staging writer per canonical destination directory among cooperating KJ processes. The Windows lock is scoped to the logged-in Windows session. Live playback and bounded analysis have separate resources. |
| Cancellation | Stop checks during occurrence expansion, between provider calls and throughout block rendering, buffered writes and finalization. A provider call, structural validation or blocking OS I/O can delay observation. |

`scheduleBytes` counts resident voice, index, track, conductor boundary, event and mix vector capacity plus retained lane structures during rendering. Preparation also uses bounded expansion records and sorting scratch. It excludes the original snapshot, tempo index, provider-private state and allocator overhead. Process peak and steady working set in the verification record include those costs. [ADR-020](../decisions/0020-streamed-production-export.md)

## Destination and cancellation

KJ canonicalizes the destination parent, rejects managed asset and recovery destinations, project files and final symlink/reparse and hard-link aliases, and captures the existing file identity before authorizing replacement. An existing output requires confirmation or `--overwrite`. An identity change or a destination appearing after selection causes a conflict. The publication lock coordinates KJ processes on a local filesystem. Keep the destination directory under the caller's control while exporting.

The worker checks available space, reserves a uniquely named sibling `.kj-write-*` directory and checks every buffered write. It closes the stream, checks the exact length, flushes the payload and reopens its header for validation. The publisher rechecks the accepted destination and enters the native same-volume replacement boundary. A cancellation accepted before this boundary prevents replacement. A request after the boundary leaves the worker to report the native result. On success POSIX flushes the parent directory and Windows requests write-through on the move. If the POSIX directory flush fails after replacement, the error states that the output was replaced and its durability is unconfirmed.

Ordinary failure or cancellation cleans the worker's own staging payload and reservation. A process killed before replacement can leave its unique staging directory and the existing destination remains available. A later export uses a fresh directory. Remove abandoned staging only after identifying the terminated writer and confirming no writer uses the directory. OS crash and physical power-loss durability are separate verification gates. Local exports have no project recovery journal.

API-004 independently retains its revision/candidate lifecycle, cancellation, grants, expiry and 96 MiB aggregate PCM reservation. It consumes the shared production signal with its own lifetime and work budgets. A live client publishes through the same exporter after musician confirmation ([ADR-051](../decisions/0051-agent-save-and-export.md)). [Retained render contract](render-analysis.md)

[Processor lifecycle](processor-lifecycle.md) applies to retained lanes. Closing the workspace cancels in-flight export and waits asynchronously for completion and retirement before destruction.
