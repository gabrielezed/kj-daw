---
name: kj-headless
description: Generate sound effects, interface sounds, music loops and layered stems with the packaged KJ headless tools (kj-headless and kj-script), without a window, display or audio device. Use for file-based game audio and agent audio generation when no KJ desktop session is open.
---

# Generating audio with packaged KJ headless

Use the `kj-headless` (Windows: `kj-headless.exe`) and `kj-script` programs from the extracted package. They run on Windows x64 and Linux x64 without a window, display, audio device or source checkout. Windows packages need no compiler runtime; Linux x64 packages need glibc 2.38 or newer. Keep both programs in the same folder. Read `GUIDE.md` in the package root or `docs/engineering/headless-audio.md` for the complete walkthrough; the four examples are in `skills/kj-headless/examples/`.

## Core workflow

1. Find your package root and work from it. Keep outputs in a separate folder such as `work` for projects and `out` for audio.
2. Create one reusable empty project:
   `kj-headless new work/empty.kj "Headless examples" --overwrite` (Windows: `.\kj-headless.exe new work\empty.kj "Headless examples" --overwrite`).
3. Write a Lua script with `kj.tracks.add`, `devices.assign-instrument`, `devices.invoke`, `devices.set-parameter`, `inserts.add`, `inserts.set-parameter`, `clips.add`, `midi.add_notes`, `markers.add` and optional `kj.render`/`kj.analyze`.
4. Run it on the empty project to make a new project:
   `kj-headless script work/empty.kj SCRIPT.lua work/asset.kj --seed N --args '{"key":value}' --report --overwrite`
5. Render the new project with `--stereo` for a two-channel mix, or `--mono` for a one-channel production mix folded as `(left + right) / 2`; without either, the historical reference sine ignores the instruments:
   `kj-headless render work/asset.kj out/asset.wav --stereo --tail trim --report --loudness --overwrite`
   Aim a level with `--lufs LUFS` or `--peak DBFS` and optional `--true-peak DBTP` (default `-1` with a target); the report adds `gainDb` and `targetCapped`. These choices apply to one mix, not `--tracks` or `--versions`. For a loop, use `--loop --range START END` or `--loop --section NAME` on a WAV; never `--tail trim` for a loop.
6. Read the JSON report: check `peakDbfs`, `integratedLufs`, `truePeakDbtp` and `clippedSamples` before delivering. Measurements are not listening.

## Package examples and commands

- **Impact with variations**: `impact.lua` (`--seed` and optional `--args '{"pitch":0}'`), render with `--stereo --tail trim --report --loudness`. Same script, seed and args are deterministic; different seeds vary pitch, decay and reverb.
- **Interface sound**: `interface.lua` (`--args '{"transpose":0}'`), render WAV and `--file-format ogg --quality 6` or `flac`/`mp3`; for a mono game asset with a level target use `render work/interface.kj out/interface-mono.wav --mono --tail trim --lufs -24 --report --overwrite`.
- **Music loop**: `loop.lua` writes the phrase once and marks it `Loop`; render `work/loop.kj out/loop.wav --stereo --loop --section Loop --tail cut --report --loudness --overwrite`. WAV carries `smpl` loop points (start 0, inclusive end frames-1); the report's `loopWarnings` names free-running modulation or passes that did not match. Set and listen in the target engine before calling it seamless.
- **Layered track**: `layered.lua` builds named tracks; render the mix and `render work/layered.kj out/layers --stereo --tracks all --tail trim --report --keep-both` for one post-effects file per layer. The folder is never replaced; `--keep-both` picks the next free name on a rerun.
- **Many assets**: `batch skills/kj-headless/examples/batch.json --jobs 2 --overwrite` reads one versioned JSON description (version 1: `output`, optional `manifest`/`jobs`, and `assets` with `script`, `fileName`, optional `name`, `args`, `seed`, `fileFormat`, `format`, `rate`, `tail`, `dither`, `silenceDb`, `quality`, `bitrateKbps`, `mono`, `loop`, `range`/`section`, `loudness`, `peak`, `truePeak`), validates the whole description with JSON places, writes every file and one ordered manifest atomically, and prints the same manifest JSON. Manifest entries hold inputs, SHA-256, measures, warnings or an error object; one failure does not hide others. Use `--overwrite` to replace existing outputs; Ctrl+C writes a truthful manifest without partial files; exit 0 ok, 1 failure, 130 cancelled, 2 usage.

## Discover instead of guessing

- `kj-headless discover-routing > out/discovery.json` lists every operation, device type, parameter name, unit, range, choice and `activeWhen`/`constraints`.
- `kj-headless discover-script > out/kj.lua` writes Lua type annotations for editors.
- Script names replace `-` with `_`; fields are checked and never guessed. Use `kj.args`, `kj.seed`, `kj.ppq`, `kj.check()`, and `pcall` for recoverable failures.
- Values: device parameters take numbers in their unit, booleans, or text such as `"120hz"`; use `devices.invoke{ track=..., operation="load-sound", arguments="sound=i:401" }` and `load-patch` with `"patch=i:8"`. Use `inserts.add{ channel=track, type="kj.reverb", value=0 }` for processor effects and `inserts.set-parameter`.
- `--stereo` or `--mono` selects production audio (`--mono` folds left and right by `(L+R)/2`); the default profile without either is the historical reference sine and ignores devices. `--mono`, `--lufs`, `--peak`, `--true-peak` and `--loop` are refused with `--tracks` and `--versions`.
- Formats: WAV `--format pcm16|pcm24|float32`, FLAC `pcm16|pcm24`, OGG `--quality 0..10`, MP3 `--bitrate 128|192|256|320` at 44.1/48 kHz. Defaults: 48 kHz, 16-bit PCM WAV.
- Native instruments and effects only; VST3 hosting is desktop Windows only. No network, file I/O or clock in Lua scripts.

## Rules

- Do not modify the package file list; create projects and audio in separate folders.
- `new`, `apply`, `import-midi`, `script` and `plan` refuse existing outputs with `conflict` unless `--overwrite` is passed; older project formats stay refused with `version`. `render` refuses an existing file unless `--overwrite` or `--keep-both` is passed. Do not pass `--overwrite` merely to make a command succeed; keep existing outputs unless replacing them is intended.
- Read `SHA256SUMS.txt` and `VERSION.txt` when reporting a build (on Linux it states the minimum glibc); keep `LICENSE` and `THIRD_PARTY_NOTICES.md` with redistributed packages.
- Say which files you created, their format, sample rate, channels, duration, loudness and peak, including the report's `gainDb`, `targetCapped` and pre-encode measurements, and what remains unverified by ear. Loop and listen in the target game engine before promising a seamless or usable asset.
