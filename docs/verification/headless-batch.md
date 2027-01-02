# Headless batch asset verification

Stage 4 of #338 step 2 ([ADR-157](../decisions/0157-batch-asset-description.md)), branch
`deepseek/headless-005-batch`. Windows 11 x64, MSVC 19.44 Release `desktop-release` with warnings as errors.
All results are measurements or file comparisons; no listening claim is made.

## What was added

- ADR-157 proposed first (`1c74ee4b`) for one versioned JSON description and `kj-headless batch DESCRIPTION.json
  [--jobs N] [--overwrite]`. New `apps/headless/batch.hpp`/`batch.cpp` own validation, execution, bounded workers,
  cancellation, manifest generation and atomic publication; `apps/headless/main.cpp` only gains the usage line,
  include and dispatch; `CMakeLists.txt` adds the new source file; no project format change and no concrete device
  or effect names in the batch code.
- Description version 1: top-level `version`, required non-empty `assets`, optional `output` (default `.`),
  `manifest` (default `<output>/manifest.json`) and `jobs` (default 1, 1 to 64; `--jobs` overrides). Each asset has
  `script`, `fileName`, optional `name`, `args`, `seed` (default 0), `fileFormat`, `format`, `rate`, `tail`,
  `dither`, `silenceDb`, `quality`, `bitrateKbps`, `mono`, `loop`, `range`/`section`, `loudness`, `peak` and
  `truePeak`; unknown fields, types, ranges, mutual exclusions, script file readability/size, safe relative unique
  output names, collisions with inputs/manifest and reserved `.kj` outputs are all collected with JSON places
  (`assets[i].field`) before any script, folder or file is written.
- Each asset runs its script through the same isolated `script::run_on_project`/`kj-script` process and public
  operations as `script` from an empty project, commits the recorded commands, resolves a section and exports
  through shared `WaveExportOptions`/`export_wave` with measurements always requested. Results are stored by
  description index and written in description order; a failed asset does not hide later ones.
- Bounded `--jobs` workers run independent scripts/preparation concurrently; local `export_wave` calls serialize
  behind a process mutex to respect the documented one-local-export-per-process budget in
  [production-export.md](../engineering/production-export.md).
- Manifest: written atomically and printed to stdout as the same JSON document; deterministic (no timestamps,
  elapsed times, pids or unordered maps) with top-level `version`, `description`, `descriptionSha256`, `output`,
  `manifest`, `status` (`ok`/`partial`/`failed`/`cancelled`), `counts` and ordered `assets`. Each asset holds
  `index`, `name`, `status`, `file`, `sha256` and `bytes` of the published file, `inputs` (script path and
  SHA-256, args, actual seed, effective render options), `measures` (rate, channels, frames, duration, peak,
  true peak, integrated LUFS, clipped samples, tails, loop boundary/pass difference, gain/capped) and `warnings`
  or a structured `error` (`code`, `message`, `stage`, optional operation/field/expected/received/line).
- Overwrite follows stage 1: existing manifest refuses the batch with `conflict` before work; an existing asset
  output fails only that asset with `conflict` and leaves its old bytes untouched; `--overwrite` publishes through
  the existing staged atomic replacement. Ctrl+C requests stop, cancels active exports/scripts, removes staging
  and publishes no partial file; the manifest is still written with completed/cancelled/error statuses and the
  process exits 130. Undocumented exit statuses: 0 all ok, 1 any failure/validation/operational error, 2 usage.
- Guide (`docs/engineering/headless-audio.md`), skill, batch example `skills/kj-headless/examples/batch.json`,
  production-export pointer, package smoke test (runs the example twice with `--jobs 2` and verifies hashes),
  backlog, CHANGELOG, current-state, handoff, decisions and verification indexes updated; generated state
  regenerated.

## Checks

| Check | Result | Observation |
| --- | --- | --- |
| Configure and build `desktop-release` | PASS | Full build all targets with warnings as errors, including new `apps/headless/batch.cpp` and `kj-desktop`. |
| Batch integration workflow | PASS | `ctest --preset desktop-release -R "^headless-batch$"`: 0.75 s. Validates two runs with `--jobs 1` and `--jobs 2 --overwrite` producing byte-identical manifests and files in description order; checks WAV/OGG/loop output hashes, manifest SHA-256 and measures, partial failure (`script_error` + successful sibling), per-asset conflict leaving old bytes and `--overwrite` replacement, all JSON validation places in one run with no output folder created, and usage exit 2. |
| Batch cancellation workflow | PASS | `ctest --preset desktop-release -R "^headless-batch-cancel$"`: 0.67 s. Cancels during a slow script with one completed asset (exit 130, `cancelled`, counts `ok 1/cancelled 1`, completed file kept, slow file absent) and during a long render while `.kj-write-*` staging exists (exit 130, `cancelled`, no output or staging left); manifest files equal parsed stdout and no partial files remain. |
| Package smoke test | PASS | Static package rebuilt; archive SHA-256 `efe37f2b3ba779172d43c9766c18add0901ab0e236f8a76f5a7c4658ec38cb08`. `tools/test-headless-package.ps1` PASS: checksums, notices, version, four examples, mono delivery, stereo/mono loop and batch manifest with `--jobs 2` twice with identical hashes. |
| Full desktop CTest | FAIL (known local environment) | `ctest --preset desktop-release --parallel 2`: 61 passed, 1 skipped, 4 failed. New `headless-batch` and `headless-batch-cancel` passed. Failures: `vst3-folders-workflow` (passes when rerun serial), `vst3-editor-isolation` (`outsider did not get the foreground`), `production-desktop-workflow` (`Three groups do not fit in the mixer`), `history-faults` (2 cases: damaged version history `bbe9f6f7`). Same environment failures recorded in stages 1 and 3; `vst3-abi-workflow` passed in this run. |
| Documentation and generated state | PASS | `pwsh -File tools/check-docs.ps1` and `tools/generate-agent-state.ps1 -Check` after regenerating the `batch` usage line. |
| Linux Release, ASan/UBSan, TSan, Windows CI | NOT RUN locally / PR CI | WSL unavailable; PR CI runs Linux, sanitizer, Windows shards and package jobs. |
| Owner listening and clean machine | NOT RUN | All results are file and measurement checks; no listening claim. |

## Accuracy and speed observations

| Case | Result |
| --- | --- |
| Manifest determinism | Same description run with `--jobs 1` and `--jobs 2 --overwrite` gives byte-identical manifest (`out-valid/manifest.json`) and identical SHA-256 for WAV, OGG and loop WAV outputs (checked by `headless-batch`). |
| Output identity and manifest hashes | Every `assets[i].sha256` equals the SHA-256 of the published file; manifest records bytes and `inputs.scriptSha256`, `inputs.args`, actual seed and effective options. Measured outputs include e.g. loop asset `loopFrames` 48,000 at 48 kHz, mono OGG channels 1, measured integrated LUFS and true peak. |
| Partial failure isolation | Two-asset batch: failed script reports `script_error`/`boom`/line 1 and no file; other asset writes its file and manifest status is `partial` with counts `ok 1, failed 1`; exit 1. |
| Validation reporting | Invalid description reports all tested places in one pass: `unknownTop`, `assets[0].fileName` traversal, `fileFormat`, `format`, `rate`, `tail`, `mono`, `seed`, unknown asset field, missing `assets[1].script`, loudness/peak conflict, duplicate asset name and output collision; no output folder is created. |
| Overwrite conflict | Existing `a.wav` sentinel stays byte-identical (`OLD`) while sibling renders and reports `conflict` for that asset; `--overwrite` replaces it atomically and manifest returns `ok`. |
| Cancellation | Exit 130 and manifest `cancelled`: script cancel kept first asset `ok` and has no slow output; render cancel removed `.kj-write-*` staging and left no `long.wav`. |
| Timing (local warm single runs) | `headless-batch` 0.75 s (multiple runs and assertions), `headless-batch-cancel` 0.67 s (two cancellations); exports serialize by the one-export-per-process budget while scripts overlap. Not a performance benchmark. |

## Decisions, omissions and uncertainties

- Assets start from an empty project; there is no template project, saved-script asset, cross-asset dependency or
  shared audio cache in this version. `seed` defaults to 0 (unlike `script` CLI's random default) so a description
  is deterministic without an explicit seed; scripts with internal randomness still need explicit seeds.
- `--jobs` overlaps isolated script runs and preparation. Actual `export_wave` calls serialize behind a mutex
  because the local export budget permits one export per process; no concurrent-export contract was changed.
- Hashing reads each published output file once into memory; very large outputs are limited by that memory.
  Manifest `warnings` currently carries render/loop warnings; `effectTailTruncated` is in `measures` and external
  MIDI warnings are not yet included. No listening claim, no clean-machine claim, no Linux/ASan local run.
- Owner listening, clean-machine checks and MCP-without-desktop step 3 remain open.
