# Generating audio with headless KJ

`kj-headless` and `kj-script` make music and sound effects from files without a window, display, audio device or the KJ source tree. They ship together in the platform package (`kj-headless-<version>-windows-x64.zip` or `.tar.gz` for Linux x64). Keep the two programs in the same folder: `kj-headless` starts `kj-script` from beside itself when a Lua script runs. Linux x64 packages need glibc 2.38 or newer; the binaries request no newer symbol version. Windows x64 packages need no compiler runtime.

The commands below are Windows PowerShell, run from the extracted package root. On Linux use `./kj-headless` and `./kj-script`; arguments, scripts, projects and outputs are the same. The package contains this guide as `GUIDE.md`, the agent skill in `skills/kj-headless/SKILL.md`, the example scripts in `skills/kj-headless/examples/`, `VERSION.txt` (including the Linux glibc requirement), `SHA256SUMS.txt`, `LICENSE`, `THIRD_PARTY_NOTICES.md` and `licenses/`.

## Before you start

- Pass `--stereo` for a two-channel production mix, or `--mono` for a one-channel production mix folded as `(left + right) / 2` (no extra gain). Without either, `render` keeps the historical mono reference sine and ignores devices. `--stereo` and `--mono` are mutually exclusive.
- `new`, `apply`, `import-midi`, `script` and `plan` refuse an existing output project with `conflict`. Pass `--overwrite` only when replacing it is intended; older project formats are still refused with `version`. `render` refuses an existing audio file unless you pass `--overwrite` (or `--keep-both` to write another file), and refuses an existing track folder unless you pass `--keep-both`. The commands below include these options so the guide can be run again in place.
- A script runs on an input project and writes a new output project. Use one empty seed project for many scripts; it can be reused because the script output is a separate file.
- `--seed` seeds Lua's `math.random` (and `kj.random(seed)` for independent streams). The same program, project, arguments and seed produce the same project and byte-identical WAV on the same build and platform. Cross-platform byte equality is not guaranteed.
- `--args` passes a JSON object read as `kj.args` in the script. Fields with hyphens in discovery names use underscores in Lua (`devices.set_parameter`, `midi.add_notes`). Device values are numbers in the parameter's unit, booleans, or text such as `"120hz"`.
- `--report` prints one JSON object on stdout. Add `--loudness` to `render` for true peak and integrated LUFS. Measurements do not replace listening.
- `--lufs LUFS` or `--peak DBFS` aims the master mix at a level using static linear gain; `--true-peak DBTP` sets the true-peak ceiling (default `-1` dBTP with a target, and alone it only attenuates if needed). The report adds `gainDb`, `targetCapped`, `integratedLufs` and `truePeakDbtp`; a silent or too-short loudness target fails with `invalid`, and mono and targets are refused for `--tracks` and `--versions`.

```powershell
New-Item -ItemType Directory -Force work, out | Out-Null
.\kj-headless.exe --version
.\kj-headless.exe new work\empty.kj "Headless examples" --overwrite
```

For the complete device, parameter and operation lists, ask the package itself (the output is large; redirect it to a UTF-8 file if you want to keep it):

```powershell
.\kj-headless.exe discover-routing
.\kj-headless.exe discover-script
```

## One impact with variations

`impact.lua` loads the Hardcore Long Kick from the built-in Drum instrument, adds a Reverb insert, and uses the seed to vary pitch, decay and reverb. The script also reads an optional `pitch` argument in semitones, and the interface script reads `transpose`, both passed as JSON with `--args`. `--tail trim` ends the file 250 ms after the audible decay.

```powershell
.\kj-headless.exe script work\empty.kj skills\kj-headless\examples\impact.lua work\impact-1.kj --seed 101 --overwrite
.\kj-headless.exe render work\impact-1.kj out\impact-1.wav --stereo --tail trim --report --loudness --overwrite
.\kj-headless.exe script work\empty.kj skills\kj-headless\examples\impact.lua work\impact-2.kj --seed 202 --overwrite
.\kj-headless.exe render work\impact-2.kj out\impact-2.wav --stereo --tail trim --report --loudness --overwrite
```

Repeating the first run with the same seed gives the same bytes:

```powershell
.\kj-headless.exe script work\empty.kj skills\kj-headless\examples\impact.lua work\impact-repeat.kj --seed 101 --overwrite
.\kj-headless.exe render work\impact-repeat.kj out\impact-repeat.wav --stereo --tail trim --overwrite
Get-FileHash out\impact-1.wav, out\impact-repeat.wav -Algorithm SHA256
```

## One interface sound

`interface.lua` uses the Wave Synth Short Pluck patch for a short two-note rising confirmation. Render WAV for editing and OGG for a smaller file; `--file-format` also accepts `flac` and `mp3`. OGG takes `--quality 0..10`; MP3 takes `--bitrate 128|192|256|320` at 44.1 or 48 kHz.

```powershell
.\kj-headless.exe script work\empty.kj skills\kj-headless\examples\interface.lua work\interface.kj --overwrite
.\kj-headless.exe render work\interface.kj out\interface.wav --stereo --tail trim --report --loudness --overwrite
.\kj-headless.exe render work\interface.kj out\interface.ogg --stereo --tail trim --file-format ogg --quality 6 --report --overwrite
.\kj-headless.exe render work\interface.kj out\interface-mono.wav --mono --tail trim --lufs -24 --report --overwrite
```

Use `--mono` for a positional game sound and `--lufs` (or `--peak`) to aim its level with static gain under the default true-peak ceiling. If the ceiling limits the requested level, the report says `"targetCapped":true`; add no limiter automatically, so reduce the target or master in the mix. `--peak -6` is the alternative sample-peak target.

## One seamless music loop

`loop.lua` sets 96 BPM so its four-bar phrase lasts exactly 10 seconds (480,000 frames at 48 kHz), writes the phrase once (Drum kick, Wave Synth bass, pad and arpeggio) and marks it as the section `Loop`. It disables drum variation, Wave Synth free oscillator phases and random modulation so passes are deterministic; otherwise a free-running phase, LFO or a noisy hit can change from pass to pass.

`render --loop --section Loop` renders that range as a periodic steady state: earlier passes warm up the prepared effects for their declared tails, the output has exactly the range's frames, and WAV writes a `smpl` chunk with loop start `0` and inclusive end `frames - 1`. The report adds `loop: true`, `loopFrames`, `loopBoundaryStep` (the sample step across the wrap), `loopPassDifference` (largest difference between the written pass and the following pass) and `loopWarnings`. A warning names free-running LFOs or modulation, a processor whose passes did not match, or an audio item that started before the range, which tells you to check the loop before shipping it. `--loop` needs `--range` or `--section`, a production WAV (`--stereo` or `--mono`), and exact-length tail `auto` or `cut`; it is refused for `--tracks`, `--versions` and FLAC, OGG or MP3. Do not use `--tail trim` on a loop: it changes the length.

```powershell
.\kj-headless.exe script work\empty.kj skills\kj-headless\examples\loop.lua work\loop.kj --overwrite
.\kj-headless.exe render work\loop.kj out\loop.wav --stereo --loop --section Loop --tail cut --report --loudness --overwrite
```

Use the WAV loop points in an audio tool, or set the whole file as the loop in a game engine. For a positional version with a level target, use `--mono --loop --section Loop --lufs -20`. Measure the result and listen in the target engine before calling it seamless.

## One layered track

`layered.lua` builds a short cue on five named tracks: Kick and Hats (Drum), Bass, Chords and Arp (Wave Synth), with reverb on Chords and Arp. Render the mixed track for preview, then write one file per layer in a new folder. `--tracks all` keeps each layer after its own inserts, fader and pan; the master is not applied to the layer files. `--effects before` or `both` adds dry files as well. `--keep-both` picks the next free folder name when the first exists (`out\layers 2` on a second run). The report lists the files, skipped channels and whether the files add up to the mix.

```powershell
.\kj-headless.exe script work\empty.kj skills\kj-headless\examples\layered.lua work\layered.kj --overwrite
.\kj-headless.exe render work\layered.kj out\layered.wav --stereo --tail trim --report --loudness --overwrite
.\kj-headless.exe render work\layered.kj out\layers --stereo --tracks all --tail trim --report --keep-both
Get-ChildItem out\layers | Select-Object Name
```

## Many assets from one description

`batch` reads one versioned JSON description (`"version": 1`) and writes every asset plus one manifest. `skills/kj-headless/examples/batch.json` generates an impact, a mono interface sound and a seamless loop in one command. Paths in the description are relative to the current directory. Top-level fields are `version`, required non-empty `assets`, optional `output` (default `.`), optional `manifest` (default `<output>/manifest.json`) and optional `jobs` (default 1, 1 to 64; `--jobs N` overrides).

Each asset names `script`, `fileName` inside `output`, optional `name` (default file stem), `args`, `seed` (default 0, so descriptions repeat deterministically), `fileFormat` (`wav`, `flac`, `ogg`, `mp3`), `format` (`pcm16`, `pcm24`, `float32`), `rate`, `tail`, `dither`, `silenceDb`, `quality`, `bitrateKbps`, `mono`, `loop`, `range` (`[startTick, endTick]`) or `section`, `loudness`, `peak` and `truePeak`. Unknown fields are rejected. The whole description is validated before anything runs, and every problem is reported with its JSON place (`assets[2].fileName`). Each asset starts from an empty project, runs its script in the isolated `kj-script` process, and renders through the shared `WaveExportOptions` contract.

```powershell
.\kj-headless.exe batch skills\kj-headless\examples\batch.json --jobs 2 --overwrite
Get-Content out\batch\manifest.json -Raw
```

The manifest is written atomically, printed to stdout and lists assets in description order: status (`ok`, `partial`, `failed` or `cancelled`), counts, and for each asset its inputs (script and SHA-256, args, actual seed, render options), output file, SHA-256 and bytes, measures, warnings or an error object. One failed asset is reported without hiding the others; stdout and the manifest file have the same JSON document. `--jobs` bounds concurrent asset work; script runs overlap while local exports still follow the one-export-per-process budget. Without `--overwrite`, an existing manifest refuses the batch with `conflict` before work starts and an existing asset file fails only that asset with `conflict`, leaving its old bytes untouched; `--overwrite` replaces atomically. Ctrl+C cancels active scripts and exports, removes partial files and still writes the manifest with completed and cancelled statuses. Exit status is 0 when every asset is `ok`, 1 when any asset failed, 130 when cancelled and 2 for wrong command-line usage.

## Notes for agents

- Inspect the output of `discover-routing` before guessing a device type or parameter. Use `--report` on scripts to see created IDs and the chosen seed; add `--save NAME` to keep a generator in the project and run it later with `saved:NAME`.
- Native instruments (`kj.drum`, `kj.wave-synth`, `kj.poly-synth`, `kj.sampler`, `kj.reference-sine`) and effects (reverb, delay, compressor, limiter, EQ, distortion and others) are built in. VST3 hosting belongs to the Windows desktop and is not available in the headless package.
- `--rate`, `--format`, `--file-format`, `--range START_TICK END_TICK`, `--section NAME`, `--tail auto|full|trim|cut`, `--silence-db DB`, `--dither`, `--mono`, `--lufs`, `--peak`, `--true-peak`, `--loop` and `--keep-both` work on production renders (`--stereo` or `--mono`). Defaults are 48 kHz, 16-bit PCM WAV, tail `auto`, no dither.
- A project file (`.kj`) and its folders are kept between runs; the rendered audio files are the deliverables. Report loudness and peaks from the report JSON and say what was measured versus heard.
- Before claiming a game asset is seamless or usable, loop it in the target engine and listen to it. The repository's `docs/verification/headless-package.md` lists what was measured and what remains open.
