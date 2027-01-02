# Local production audio export

## Desktop and headless

Choose **File → Render…** (Ctrl+Alt+R). The window sets the source, range (whole project, time selection or a named section), the file type (**WAV**, **FLAC**, **OGG** or **MP3**), the applicable format options (bit depth and dither for WAV/FLAC; quality and approximate bitrate for OGG Vorbis; constant bitrate 128, 192, 256 or 320 kbps at 44.1 or 48 kHz for MP3), rate, tail, delivery channel and level target, file name, folder and what happens when the file exists. **Delivery** chooses **STEREO** or **MONO** (`(left + right) / 2`) and **OFF**, **LUFS**, **PEAK** or **CEILING** with a target level and true-peak ceiling; these apply to a master mix, not separate tracks or versions. It shows the expected length and size (`~` estimate for compressed formats) before the start, names muted and soloed tracks, then shows progress with **Cancel**, and at the end peak, true peak, loudness, applied gain and clipping with **Show in Folder**. The last settings return the next time.

KJ takes the current immutable musical snapshot, including unsaved edits and available assets, when it starts the export. The window can be closed while it works: the export row shows progress and **Cancel Export**. Edits, project replacement and normal transport remain available. Exports keep the admitted source after an edit or project replacement. Closing the application requests cancellation and waits asynchronously for the export to stop or finish publishing. Export never starts playback. For an admitted external instrument, the desktop attempts an editor checkpoint before selecting the immutable revision and catalog. Failed or pending capture blocks publication, and each export prepares its own processors. See [VST3 instrument state and timing](vst3-instruments.md).

```powershell
kj-headless render song.kj song.wav --stereo
kj-headless render song.kj archive.flac --stereo --file-format flac --format pcm24 --dither --report
kj-headless render song.kj preview.ogg --stereo --file-format ogg --quality 7 --tail trim --keep-both --report --loudness
kj-headless render song.kj share.mp3 --stereo --rate 44100 --file-format mp3 --bitrate 320 --report --loudness
kj-headless render song.kj excerpt.wav --stereo --range 30720 76800 --rate 44100 --report
kj-headless render song.kj song.wav --stereo --overwrite --report
kj-headless render song.kj song.wav --stereo --format pcm24 --dither --tail trim --silence-db -72 --keep-both --report --loudness
kj-headless render song.kj sound-mono.wav --mono --tail trim --lufs -18 --report
kj-headless render song.kj sound-peak.wav --stereo --peak -6 --true-peak -1 --report
kj-headless render song.kj quiet.wav --stereo --true-peak -20 --report
kj-headless render song.kj loop.wav --stereo --loop --section Loop --tail cut --report
```

| Option | Meaning |
| --- | --- |
| `--file-format` | `wav` (default), `flac`, `ogg` or `mp3` ([ADR-111](../decisions/0111-audio-export-formats.md)). |
| `--format` | `pcm16` (default), `pcm24` or `float32`. FLAC allows `pcm16` and `pcm24` only; OGG and MP3 refuse `--format`. Float WAV files keep samples above full scale. |
| `--quality` | OGG Vorbis VBR quality from `0` to `10` (default `6`, ~192 kbps). Refused for WAV, FLAC and MP3. |
| `--bitrate` | Constant MP3 bitrate in kbps: `128`, `192` (default), `256` or `320`, at `44100` or `48000` Hz only. Refused for WAV, FLAC and OGG. |
| `--solo` | Writes only what Solo leaves audible (**SOLO ONLY** in the window). Otherwise Solo is ignored ([ADR-073](../decisions/0073-solo-is-for-listening.md)). |
| `--only-tracks` | Writes only the listed track IDs using Solo audibility rules (keeping parents, groups, sends and sidechain keys without modifying the project). Mutually exclusive with `--solo` and `--tracks`. |
| `--dither` | Triangular dither with a fixed seed, for 16-bit and 24-bit WAV and FLAC files. Equal settings give equal files. |
| `--tail` | `auto` (default) keeps the tail of the whole arrangement and cuts a range at its end. `full` lets what sounds at the end finish. `trim` ends the file 250 ms after the last sample above the threshold, also when that lies before the end of the range. `cut` ends at the range or arrangement end. Effects that ring for more than ten seconds are followed until they fade, up to 60 seconds ([ADR-070](../decisions/0070-audible-effect-tails.md)). |
| `--silence-db` | Trim threshold from -96 to -48 dBFS, -80 by default. |
| `--loudness` | Adds true peak and integrated loudness to `--report`. |
| `--mono` | Production one-channel mix folded as `(left + right) / 2`; mutually exclusive with `--stereo`. |
| `--lufs` | Integrated BS.1770 loudness target in LUFS (-70 to 0), with static linear gain; mutually exclusive with `--peak`. |
| `--peak` | Sample-peak target in dBFS (-96 to 0), with static linear gain; mutually exclusive with `--lufs`. |
| `--true-peak` | True-peak ceiling in dBTP (-96 to 0). With a target the default is `-1` dBTP; alone it only attenuates if needed. |
| `--loop` | Renders the chosen `--range` or `--section` as a stationary periodic loop in a WAV: exact range frames warmed by earlier passes through the effects, with a `smpl` chunk whose loop starts at 0 and inclusive end is `frames - 1`. Needs a production switch (`--stereo` or `--mono`) and tail `auto` or `cut`; refused for FLAC, OGG, MP3, `--tracks` and `--versions`. The report adds `loop`, `loopFrames`, `loopBoundaryStep`, `loopPassDifference` and `loopWarnings` (free-running modulation or mismatched passes). |
| `--keep-both` | Writes `song 2.wav` (or `.flac` / `.ogg` / `.mp3`) when the target file exists. |

These options need `--stereo` or `--mono` (except `--only-tracks`, which works in mono reference renders too). `--tracks` and `--versions` accept neither `--mono`, level targets nor `--loop`; they stay stereo without the master chain. The live `export.wav` method and `kj_export_wav` take the same values (for choosing tracks on an agent render, use `tracks` on `render.submit` / `kj_render_audio`). [ADR-061](../decisions/0061-render-options.md), [ADR-111](../decisions/0111-audio-export-formats.md), [ADR-156](../decisions/0156-mono-loudness-and-loops.md)

`kj-headless batch DESCRIPTION.json` composes this export contract for many independent assets, with per-asset scripts, seeds and options, an ordered manifest of inputs, SHA-256, measures, warnings or errors, and `--jobs` bounded parallelism; see [ADR-157](../decisions/0157-batch-asset-description.md). The CLI accepts integer rates from 8,000 to 192,000 Hz (44,100 or 48,000 Hz for MP3). The default profile without `--stereo` or `--mono` is the historical mono reference, with its original signal and 120-second and 60-million-note-frame limits. A loop request requires a constant tempo from the start of the song (the synthetic warm-up passes keep the tick phase), and reports the difference between the written pass and the following pass so a free-running LFO or non-periodic processor is visible rather than hidden. A successful export is silent on stdout by default. `--report` emits one JSON object with renderer identity/version (`native-stereo`, `native-mono` or `reference-sine`), sample rate, channels, start frame, frame count, duration, scheduled work, over-range counts, `fileFormat`, `format`, `quality` (for OGG), `bitrateKbps` (for MP3), `dither`, `tail`, `trimmedFrames`, `measurementsStage` (`"pre-encode"` — peak, true peak, loudness and over-range counts are measured on the rendered mix before encoding), peak, clamped samples, effect tail frames, whether an effect was cut while it still sounded, and available memory accounting. Requests with `--mono` add `mono: true`; requests with a target or ceiling add `targetLufs` or `targetPeakDbfs`, `truePeakCeilingDbtp`, `gainDb`, `targetCapped`, and `truePeakDbtp`/`integratedLufs` measured on the final output. Loop requests add `loop: true`, `loopFrames`, `loopBoundaryStep`, `loopPassDifference` and `loopWarnings`. `--mono` and targets apply static gain before dither, quantization and encoding; no limiter is added, and a target the ceiling cannot reach is reported capped. Errors go to stderr. Ctrl+C requests cancellation and cancellation exits with status 130.

### Separate tracks

Set **Source** to **Separate tracks** to write tracks and groups to their own files, before effects, after effects or both. The list beside the options shows every track and group: click one to switch its lamp. **Suggested** chooses all tracks and the groups fed only by sends. The files go to a new folder with the chosen name and use the extension of the chosen file type (`.wav`, `.flac`, `.ogg` or `.mp3`).

```powershell
kj-headless render song.kj stems --stereo --tracks all --effects both --file-format flac --format pcm24 --report
kj-headless render song.kj stems --stereo --tracks 3,5 --effects before --keep-both
```

`--tracks` takes `all` or track and group IDs, `--effects` takes `before`, `after` (default) or `both`. Range, rate, file format, sample format, quality, bitrate, dither and tail work as for a mix. `--overwrite`, `--loudness`, `--mono`, `--lufs`, `--peak` and `--true-peak` do not apply. A parent track holds its children, so `all` leaves out parents without material of their own. The report lists the files, the skipped channels and whether the files add up to the mix. [ADR-074](../decisions/0074-separate-track-files.md)

### Several versions

Set **Source** to **Versions** to write one master mix for each variant that you choose, such as a vocal up and two masters. **Suggested** chooses every whole mix that is not put away. The files go to a new folder and are named after the song and the variant.

```powershell
kj-headless render song.kj mixes --stereo --versions suggested --format pcm24 --report --loudness
kj-headless render song.kj mixes --stereo --versions 0,112 --tail trim --keep-both
```

`--versions` takes `suggested`, `all` or variant IDs, where 0 is Original. The other options work as for a mix, except `--overwrite`, `--mono`, `--lufs`, `--peak` and `--true-peak`. [ADR-131](../decisions/0131-versions-in-one-render.md)

## Timing and storage

The stereo profile is `native-stereo`, version 1. Its frame endpoints use the admitted [exact integrated tempo map](timing-maps.md#numerical-contract). Meter supplies timeline context without changing frame positions. Full output starts at frame zero and ends at the greater of the last placement endpoint and the last prepared sounding endpoint. That includes provider release and one-shot tails and preserves arrangement gaps. The default empty arrangement has zero frames.

The CLI range is `[startTick,endTick)`, starting before the arrangement end and ending up to the end of the bar holding the last element plus 8 trailing bars (`render_trailing_bars`), filled with silence and ringing tails, and at least one frame long after independently flooring each endpoint. Named sections keep their full length (for example, an 8-bar section whose last note ends early writes exact 8 bars), while a section starting at or after the arrangement end is still refused. An intersecting occurrence contributes at its original note-relative offset, including a tail that began in an earlier placement. With the default tail, audio after the exclusive endpoint is clipped. With `full` or `trim`, no note or audio item starts after it, held ones are released there, and automation after it still applies.

Plain production formats (stereo or mono) write in a single pass through `AudioFileEncoder` and `BoundedTailSink` ([ADR-111](../decisions/0111-audio-export-formats.md)); a target or ceiling measures the render first and then writes it with static gain. Frames after the last audible sample are held back in bounded memory (spilling to a temporary file inside the staging directory on long silent spans in `trim` mode) so trailing silence never reaches compressed encoders and no format is encoded twice. For WAV, the writer computes a complete 44-byte (PCM) or 58-byte (float) header, streams through a 64 KiB buffer and verifies the final staging length and header bytes before replacement; mono 24-bit files with an odd data length include the RIFF pad byte. Integer FLAC quantizes and clamps with the exact same `Dither` and scaling as integer WAV, producing bit-for-bit equal decoded samples. OGG Vorbis encodes floating-point samples with a deterministic stream serial number and no timestamps. MP3 uses `libmp3lame` at constant 128, 192, 256 or 320 kbps (`44.1` or `48` kHz) and writes a LAME Info/Xing tag frame carrying exact encoder delay and padding so KJ's MP3 importer (#218) removes the silence accurately. Equal projects and settings give byte-for-byte equal files across all four formats; lossy decoders (OGG and MP3) can overshoot 0 dBFS on hot mixes.

| Budget | Local stereo production export |
| --- | --- |
| Output | One or two channels (master mix), WAV (`pcm16`, `pcm24`, `float32`), FLAC (`pcm16`, `pcm24`), OGG Vorbis (`quality 0..10`) or MP3 (`128`/`192`/`256`/`320` kbps at 44.1 or 48 kHz), 8–192 kHz for WAV/FLAC/OGG, at most 7,200 seconds including a full render's tail |
| RIFF | WAV files must stay below 4 GiB (`2³² − 1` bytes after the first eight). A WAV frame takes 2, 3 or 4 bytes in mono and 4, 6 or 8 in stereo, so higher rates and depths can hit this bound first. FLAC, OGG Vorbis and MP3 are not bound by the RIFF limit. Disk staging checks available space in the selected directory before writing. |
| Schedule | Up to 262,144 expanded source placements, expanded notes and sounding prepared occurrences, counted separately. Up to 8,192 sounding tracks and 64 concurrent voices including tails. |
| Work | Up to 4 billion occurrence-frames intersecting the output, including tails. Range renders still prepare the admitted arrangement. With a [retained lane](../decisions/0021-retained-processors.md), charge one frame per lane through the range end and include native work in the discarded prefix. |
| Resources | Snapshot shares immutable project audio with the caller. Exports have no audio limit of their own: recordings over the [memory budget](audio-assets.md) are read from the disk. An export is refused when one could not be loaded there either. Provider note payloads have at most 64 inline bytes plus shared references. The current catalog reuses media backing without per-occurrence sample copies. |
| Concurrency | One local export per process and one staging writer per canonical destination directory among cooperating KJ processes. The Windows lock is scoped to the logged-in Windows session. Live playback and bounded analysis have separate resources. |
| Cancellation | Stop checks during occurrence expansion, between provider calls and throughout block rendering, buffered writes and finalization. A provider call, structural validation or blocking OS I/O can delay observation. |

`scheduleBytes` counts resident voice, index, track, conductor boundary, event and mix vector capacity plus retained lane structures during rendering. Preparation also uses bounded expansion records and sorting scratch. It excludes the original snapshot, tempo index, provider-private state and allocator overhead. Process peak and steady working set in the verification record include those costs. [ADR-020](../decisions/0020-streamed-production-export.md)

## Destination and cancellation

KJ canonicalizes the destination parent, rejects managed asset and recovery destinations, project files and final symlink/reparse and hard-link aliases, and captures the existing file identity before authorizing replacement. An existing output requires confirmation or `--overwrite`. An identity change or a destination appearing after selection causes a conflict. The publication lock coordinates KJ processes on a local filesystem. Keep the destination directory under the caller's control while exporting.

The worker checks available space, reserves a uniquely named sibling `.kj-write-*` directory and checks every buffered write. It closes the stream, checks the exact length, flushes the payload and reopens its header for validation. The publisher rechecks the accepted destination and enters the native same-volume replacement boundary. A cancellation accepted before this boundary prevents replacement. A request after the boundary leaves the worker to report the native result. On success POSIX flushes the parent directory and Windows requests write-through on the move. If the POSIX directory flush fails after replacement, the error states that the output was replaced and its durability is unconfirmed.

Ordinary failure or cancellation cleans the worker's own staging payload and reservation. A process killed before replacement can leave its unique staging directory and the existing destination remains available. A later export uses a fresh directory. Remove abandoned staging only after identifying the terminated writer and confirming no writer uses the directory. OS crash and physical power-loss durability are separate verification gates. Local exports have no project recovery journal.

API-004 independently retains its revision/candidate lifecycle, cancellation, grants, expiry and 96 MiB aggregate PCM reservation. It consumes the shared production signal with its own lifetime and work budgets. A live client publishes through the same exporter after musician confirmation ([ADR-051](../decisions/0051-agent-save-and-export.md)). [Retained render contract](render-analysis.md)

[Processor lifecycle](processor-lifecycle.md) applies to retained lanes. Closing the workspace cancels in-flight export and waits asynchronously for completion and retirement before destruction.
