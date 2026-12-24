# ADR-061 Render window and export options

Status: proposed, implemented for WAV (issue [#148](https://github.com/gabrielezed/kj-daw/issues/148), EXPORT-002). FLAC and MP3 are open.

## Context

The desktop exported the whole arrangement as 16-bit PCM at 48 kHz after a file dialog. Ranges, sections and other rates existed only in the CLI and the live session. A long release or reverb ended the file only when every tail had finished, and no surface told the musician how loud the result was.

## Decision

One value, `WaveExportOptions`, describes an export beyond its range and rate. The desktop, `kj-headless render --stereo` and `export.wav` all fill that value and call the same `export_wave`, so equal settings give equal files.

| Option | Values | Default |
| --- | --- | --- |
| Samples | `pcm16`, `pcm24`, `float32` | `pcm16` |
| Dither | off, or triangular over one step each way (integer samples only) | off |
| Tail | `auto`, `full`, `trim`, `cut` | `auto` |
| Trim threshold | −96 to −48 dBFS | −80 dBFS |

**Defaults keep old results.** Without options a file has the same bytes as before. `auto` keeps the tail of the whole arrangement and cuts a range at its end, as both did.

**Dither is reproducible.** The generator has a fixed seed and advances once per sample, so the same project and settings always give the same file on every surface.

**Tail.** `full` on a range starts nothing after the range ends and lets what sounds there finish. `trim` renders like `full`, then ends the file 250 ms after the last sample above the threshold. The hold keeps the quiet end of a reverb and avoids a click. Tails that reach the ten second bound of declared effects are followed by ear up to 60 seconds ([ADR-070](0070-audible-effect-tails.md)). Trimming happens on the staging file before publication, so the header is written once with its final length.

**Measurements.** Peak and clamped samples come from the signal before conversion, true peak and integrated loudness from the loudness analyzer of [ADR-040](0040-listening-analysis.md) in the same pass. The desktop and live exports always measure. The CLI adds true peak and loudness to its report with `--loudness`, because oversampling costs time on long songs.

**Destination.** The desktop asks, replaces or keeps both. Keep both uses the numbering of [ADR-051](0051-agent-save-and-export.md), also as `--keep-both` in the CLI. Live clients still propose a name and the musician confirms it. The confirmation names the sample format and tail.

**Desktop.** File > Render replaces the direct export command. The window shows length and size before the start, warns about muted and soloed tracks, and reports the measurements at the end. The last settings persist in the user preferences, not in the project, because they describe a delivery and not the music.

## Alternatives

- **Trim only below digital silence.** Long reverbs stay above it for many seconds, which is the reported problem.
- **A fade at the cut.** It changes the audio that is kept. A threshold well below audibility with a hold does not.
- **Random dither seed.** Two exports of one project would differ, and files could no longer be compared.
- **Storing the settings in the project.** That would make a delivery choice an undoable musical edit and need a format change.

## Consequences

- Trimming also removes silence that lies before the end of the arrangement or range. Use `full` or `cut` when the length matters, for example for a loop.
- Automation after the end of a range still applies to its tail.
- Loudness of a float file is measured on audio limited to full scale. Its peak is not limited.
- The retained render behind `render.submit` stays 16-bit and refuses a tail choice.

## Not included

FLAC and MP3, and exports of checkpoints. Separate files per track or group follow in [ADR-074](0074-separate-track-files.md).
