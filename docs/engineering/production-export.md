# Local production WAV export

## Desktop and headless

Choose **File → Export Stereo WAV…**, select the destination and confirm replacement when offered. KJ takes the current immutable musical snapshot, including unsaved edits and available assets, when it starts the export. The export row shows the format, approximate arrangement length during preparation, processed audio duration during rendering, finalization and **Cancel export**. Full arrangement at 48 kHz is the desktop default. Edits, project replacement and normal transport remain available. Exports keep the admitted source after an edit or project replacement. Closing the application requests cancellation and waits asynchronously for the export to stop or finish publishing. Export never starts playback. For an admitted external instrument, the desktop attempts an editor checkpoint before selecting the immutable revision and catalog. Failed or pending capture blocks publication, and each export prepares its own processors. See [VST3 instrument state and timing](vst3-instruments.md).

```powershell
kj-headless render song.kj song.wav --stereo
kj-headless render song.kj excerpt.wav --stereo --range 30720 76800 --rate 44100 --report
kj-headless render song.kj song.wav --stereo --overwrite --report
```

The CLI accepts integer rates from 8,000 to 192,000 Hz. The default profile without `--stereo` is the historical mono reference, with its original signal and 120-second and 60-million-note-frame limits. A successful export is silent on stdout by default. `--report` emits one JSON object with renderer identity/version, sample rate, channels, start frame, frame count, duration, scheduled work, over-range counts and available memory accounting. Errors go to stderr. Ctrl+C requests cancellation and cancellation exits with status 130.

## Timing and storage

The stereo profile is `native-stereo`, version 1. Its frame endpoints use the admitted [exact integrated tempo map](timing-maps.md#numerical-contract). Meter supplies timeline context without changing frame positions. Full output starts at frame zero and ends at the greater of the last placement endpoint and the last prepared sounding endpoint. That includes provider release and one-shot tails and preserves arrangement gaps. The default empty arrangement has zero frames.

The CLI range is `[startTick,endTick)`, within the arrangement extent and at least one frame long after independently flooring each endpoint. An intersecting occurrence contributes at its original note-relative offset, including a tail that began in an earlier placement. Audio after the exclusive endpoint is clipped. The desktop currently exports the full arrangement.

The writer computes a complete 44-byte PCM16 header from the exact frame count before beginning data writes. Left and right samples are little endian and interleaved. The writer streams through a 64 KiB output buffer and verifies the final staging length and header bytes before replacement. Stereo float scratch, interleaved PCM block and mixer scratch occupy 149 KiB on the [retained foundation MSVC x64 build](../verification/windows-retained-processors.md), independently of duration.

| Budget | Local stereo production export |
| --- | --- |
| Output | Two channels, signed PCM16, 8–192 kHz, at most 7,200 seconds including a full render's tail |
| RIFF | `36 + frames × 4 ≤ 2³² − 1`. Higher rates can hit this bound first. Disk staging needs `44 + frames × 4` bytes in the selected directory. |
| Schedule | Up to 262,144 expanded source placements, expanded notes and sounding prepared occurrences, counted separately. Up to 8,192 sounding tracks and 64 concurrent voices including tails. |
| Work | Up to 4 billion occurrence-frames intersecting the output, including tails. Range renders still prepare the admitted arrangement. With a [retained lane](../decisions/0021-retained-processors.md), charge one frame per lane through the range end and include native work in the discarded prefix. |
| Resources | Snapshot shares immutable project audio with the caller. Up to 256 MiB of unique decoded and encoded backing combined. Provider note payloads have at most 64 inline bytes plus shared references. The current catalog reuses media backing without per-occurrence sample copies. |
| Concurrency | One local export per process and one staging writer per canonical destination directory among cooperating KJ processes. The Windows lock is scoped to the logged-in Windows session. Live playback and bounded analysis have separate resources. |
| Cancellation | Stop checks during occurrence expansion, between provider calls and throughout block rendering, buffered writes and finalization. A provider call, structural validation or blocking OS I/O can delay observation. |

`scheduleBytes` counts resident voice, index, track, conductor boundary, event and mix vector capacity plus retained lane structures during rendering. Preparation also uses bounded expansion records and sorting scratch. It excludes the original snapshot, tempo index, provider-private state and allocator overhead. Process peak and steady working set in the verification record include those costs. [ADR-020](../decisions/0020-streamed-production-export.md)

## Destination and cancellation

KJ canonicalizes the destination parent, rejects managed asset and recovery destinations, project files and final symlink/reparse and hard-link aliases, and captures the existing file identity before authorizing replacement. An existing output requires confirmation or `--overwrite`. An identity change or a destination appearing after selection causes a conflict. The publication lock coordinates KJ processes on a local filesystem. Keep the destination directory under the caller's control while exporting.

The worker checks available space, reserves a uniquely named sibling `.kj-write-*` directory and checks every buffered write. It closes the stream, checks the exact length, flushes the payload and reopens its header for validation. The publisher rechecks the accepted destination and enters the native same-volume replacement boundary. A cancellation accepted before this boundary prevents replacement. A request after the boundary leaves the worker to report the native result. On success POSIX flushes the parent directory and Windows requests write-through on the move. If the POSIX directory flush fails after replacement, the error states that the output was replaced and its durability is unconfirmed.

Ordinary failure or cancellation cleans the worker's own staging payload and reservation. A process killed before replacement can leave its unique staging directory and the existing destination remains available. A later export uses a fresh directory. Remove abandoned staging only after identifying the terminated writer and confirming no writer uses the directory. OS crash and physical power-loss durability are separate verification gates. Local exports have no project recovery journal.

API-004 independently retains its revision/candidate lifecycle, cancellation, grants, expiry and 96 MiB aggregate PCM reservation. It consumes the shared production signal with its own lifetime and work budgets. A live client publishes through the same exporter after musician confirmation ([ADR-051](../decisions/0051-agent-save-and-export.md)). [Retained render contract](render-analysis.md)

[Processor lifecycle](processor-lifecycle.md) applies to retained lanes. Closing the workspace cancels in-flight export and waits asynchronously for completion and retirement before destruction.
