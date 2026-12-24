# ADR-074 Separate files for tracks and groups

Status: proposed, implemented for WAV (issue [#149](https://github.com/gabrielezed/kj-daw/issues/149), EXPORT-002).

## Context

A musician who hands a song to someone else, or continues it in another program, needs every track as its own file. Until now that took one export per track with Solo or Mute, which also changes the project. The files then had different lengths, and nothing captured a track before its effects.

## Decision

**One render, many files.** `export_tracks` renders the project once with the production mixer and records channels as they pass. All files share start, length, rate and format. A capture is moved by the latency of its own effects, so files line up with each other and with the mix.

| Capture | Contents |
| --- | --- |
| `before` | The instrument or audio items of a track, without its inserts, volume, pan and their automation |
| `after` (default) | The channel after inserts, volume, pan and automation, before its group and the master |
| `both` | One file of each |

**Which channels.** Without a list: every track, plus the groups that no track uses as its output, such as a shared reverb fed by sends. A group that tracks play into would repeat them, so it is left out unless named. Groups have no `before` file, because their input is other channels. A list names tracks and groups by ID, 200 files at most.

**Mute and Solo.** Muted and empty channels get no file and are reported with the reason. Solo is ignored, since it is a way of listening ([ADR-073](0073-solo-is-for-listening.md)), and the `solo` option of a mix is refused. An export with nothing left to write is refused.

**Sum of the files.** Master gain, inserts and automation never reach the files. `addsUpToMix` is true when the `after` files alone give the mix: master neutral, no chosen group plays twice and no sound left out. In 32-bit float the sum then differs from the mix by less than 10⁻⁵ of full scale (−100 dBFS) per sample. Integer formats add their own rounding and dither for each file.

**A new folder, all or nothing.** Files are written in a hidden sibling folder, which gets its final name in one step when every file is complete. Cancelling or failing leaves nothing. An existing folder is never joined or replaced: `--keep-both`, the live session and the desktop use the next free number. Files are named `03 Bass (post FX).wav` by position among all tracks, then groups. The number keeps equal names apart, and characters or lengths that Windows refuses are replaced or shortened.

**Every surface.** The Render window offers **Separate tracks** as its source, `kj-headless render --stereo --tracks`, the live method `export.tracks` and `kj_export_tracks` take the same options as a mix ([ADR-061](0061-render-options.md)). The live session asks the musician once, naming how many files the answer covers ([ADR-051](0051-agent-save-and-export.md)).

## Alternatives

- **One render per track.** Time grows with the number of tracks, and sidechain keys would be silent. With one render a compressor keyed by the kick still ducks in the bass file.
- **Group files by default.** The sum would count those tracks twice.
- **Volume in the `before` file.** The issue asks for the dry sound, and a fader near zero would make the file useless.
- **Replacing a folder.** It would delete files that KJ did not write.

## Consequences

- Disk staging needs the size of the whole set. The 4 GiB limit applies to each file.
- Trimming uses the sound of all files together, so they keep one length.
- Files report peak and clipping. Loudness and true peak are left out, because oversampling every file costs time and the mix is what gets a loudness target.
- A muted key track still drives a sidechain exactly as it does in the mix.

## Not included

FLAC and MP3, one file per section, and master effects applied to each file.
