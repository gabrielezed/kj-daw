# ADR-157 | One versioned description for a batch of generated assets

Status: proposed; implemented as step 2 stage 4 of #338. Extends the headless examples of [ADR-156](0156-mono-loudness-and-loops.md)
and composes the public script and export operations described there and in [ADR-061](0061-render-options.md).

## Context

A game or another project usually needs several generated files at once: several impacts with different seeds,
an interface sound in mono with a level target, a seamless loop and possibly lossy variants. Running `script` and
`render` once per file leaves the caller to schedule the work, collect the results, compute file hashes and decide
what to do when one asset fails or the run is cancelled. A shell loop can do that poorly: one failure tends to hide
later assets, parallel runs write in unspecified order and an interrupted run leaves partial files without a
truthful record.

## Decision

- **One command and one description.** Add `kj-headless batch DESCRIPTION.json [--jobs N] [--overwrite]`. The
  description is a single UTF-8 RFC 8259 JSON document with `"version": 1`. Paths in it are relative to the current
  directory, like other CLI arguments. Required top-level fields are `version` and a non-empty `assets` list (at
  most 1,024 entries). Optional top-level fields are `output` (output folder, default `"."`), `manifest` (manifest
  file, default `<output>/manifest.json`) and `jobs` (default 1, 1 to 64; `--jobs` overrides it).
- **Per-asset inputs.** Each asset is an object with:
  - `script` (required path to a Lua program read by the isolated `kj-script` process, maximum 64 KiB),
  - `name` (optional identifier, default the file name without extension, unique in the batch),
  - `fileName` (required relative output file name inside `output`),
  - `args` (optional JSON value passed as `kj.args`), `seed` (optional integer 0 to 2^53-1, default 0 so a
    description is deterministic unless a seed is given; the manifest records the seed actually used),
  - `fileFormat` (`wav` default, `flac`, `ogg` or `mp3`), `format` (`pcm16` default, `pcm24` or `float32`),
    `rate` (8000 to 192000, default 48000), `tail` (`auto`, `full`, `trim` or `cut`), `dither`, `silenceDb`,
    `quality` (OGG 0 to 10), `bitrateKbps` (MP3 128, 192, 256 or 320),
  - `mono` (bool, default false), `loop` (bool, default false), `range` (`[startTick, endTick]`) or `section`
    (named section; mutually exclusive with `range`), `loudness` (LUFS target), `peak` (sample-peak target) and
    `truePeak` (true-peak ceiling). These fields map one-to-one to `WaveExportOptions` and `RenderConfig` and obey
    the same validation; every asset is a production render and is measured so its manifest has measures.
  Unknown fields at any level are errors. Whole-document validation runs before any script, folder, output or
  manifest is written and reports every independent problem with its JSON place (`assets[2].fileName`, ...):
  syntax, version, unknown or duplicate fields, types, ranges, mutually exclusive options, script readability and
  size, relative-safe unique output names, output names distinct from each other, the manifest and the input files,
  and no `.kj` outputs.
- **Execution composes public operations.** Each asset starts from a new empty project named after the asset,
  runs its script through the same `script::run_on_project` isolation and public operations as `script`, commits
  the recorded commands, resolves a named section against the resulting project and renders with the shared
  `export_wave`/`WaveExportOptions` contract. Nothing is shared between assets except the immutable device catalog
  and services, so results do not depend on scheduling order.
- **Bounded parallelism, stable order.** `--jobs` (or `jobs`) runs at most that many assets concurrently with
  independent worker state and cancellation tokens. Script isolation and preparation overlap across assets; the
  shared local export budget allows one export per process ([production export](../engineering/production-export.md)),
  so `export_wave` calls serialize behind a process mutex while staying bounded. Results are stored by description
  index and the manifest always lists assets and fields in description order, so the same description and seeds
  produce the same manifest bytes and files regardless of `--jobs`. Unavailable script isolation or a failed asset
  affects only that asset; the remaining assets still run and appear in the manifest.
- **Per-asset errors and exit status.** A script failure, missing section, conflict, I/O error or render error is
  recorded on that asset as `{"code", "message", "stage", ...}` (including the script line and operation when
  known) and does not stop other assets. Exit status is 0 when every asset is `ok`, 1 when any asset failed or an
  operational error occurred (and on validation errors), 130 when cancelled, and 2 for CLI usage errors.
- **Manifest and hashes.** After the run, one JSON manifest is written atomically to the manifest path and the
  same document is printed to standard output. It contains `version`, `description`, `descriptionSha256`,
  `output`, `manifest`, `status` (`ok`, `partial`, `failed` or `cancelled`), `counts` and an ordered `assets` array.
  Each asset entry always carries its `index`, `name`, `status`, `file`, `inputs` (script path and SHA-256, args,
  actual seed and effective render options), `sha256`, `bytes`, `measures` (sample rate, channels, frames,
  duration, peak dBFS, true peak dBTP, integrated LUFS, clipped samples, and loop/gain measures when applicable),
  `warnings` (loop warnings and other render warnings) and an `error` object or `null`. No timestamps, elapsed
  times, process ids or map iteration order enter the manifest, so repeated runs are deterministic.
- **Overwrite and cancellation.** Overwrite follows stage 1: an existing manifest is refused with `conflict` before
  any work unless `--overwrite` is passed; an existing asset output is refused with `conflict` for that asset while
  other assets continue and the old file stays untouched; with `--overwrite`, publication is atomic through the
  existing staged publication. Ctrl+C (or a stop request) stops scheduling new assets, kills/cancels active
  scripts and renders, removes every staging file and publishes no partial asset. The run still writes the
  manifest with the completed assets `ok`, active/failed ones marked `error`/`cancelled` as appropriate and
  unstarted ones `cancelled`, then exits 130. A file that was already published before cancellation remains and is
  recorded with its hash.

## Alternatives

- **A shell loop or several `script`/`render` commands.** No single truth for failures/cancellation, no ordered
  manifest and no bounded parallelism; rejected.
- **A new project file or stored batch project.** Assets are independent; storing a description in the project
  would tie game assets to a desktop project and change the format for no benefit; rejected.
- **An MCP-only interface.** The issue explicitly notes MCP without the desktop is a later, security-reviewed step;
  the package needs a file-based command; rejected.
- **Letting workers write the manifest.** Concurrent appends or unordered results break determinism; the main
  thread owns the manifest; rejected.
- **Computing hashes from the render buffer instead of the published file.** The manifest must identify the file a
  consumer receives, including encoding; hashing the published file catches encoding/write differences; rejected.
- **Silent overwrite or automatic suffixes.** Stage 1 established explicit refusal with `conflict` and explicit
  `--overwrite`; rejected.

## Consequences

- A batch description is a public versioned contract: adding fields requires a new version or a backwards-compatible
  optional field, and `docs/engineering/headless-audio.md` plus the `kj-headless` skill document the schema.
- Each asset pays for one isolated script process and one export; `--jobs` overlaps script runs and preparation
  across independent assets but multiplies CPU and memory use, while the export phase stays serialized by the shared
  one-export-per-process budget. Defaults stay at 1 for predictable resources.
- Scripts cannot read an existing project or saved script in this version; an asset starts from an empty project.
  A template project or cross-asset dependencies would be a later extension.
- Hashing reads each published file once; very large files temporarily use file-sized memory in this version.
- The manifest is ordered and deterministic, but a failed asset leaves any old file untouched; a consumer must
  check `status` and the per-asset status rather than assuming every listed file was written by this run.
