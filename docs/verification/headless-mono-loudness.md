# Headless mono output and loudness targets verification

#338 step 2 stage 2, branch `deepseek/headless-003-mono-loudness` from stage 1 (`43c374a7`), working tree before the stage commit. Local environment: Windows 11 Pro, CMake 4.4.4 (Kitware), Ninja, MSVC 19.44 with `KJ_WARNINGS_AS_ERRORS=ON`, Release x64. Linux x64 and WSL were unavailable locally; Linux, sanitizer and package CI checks are reported from the stage PR.

## Checks

| Check | Result | Observation |
| --- | --- | --- |
| Desktop Release configure and build | PASS | Targets `kj-headless`, `kj-tests` and `kj-desktop` built with the MSVC x64 developer shell; `ki-desktop` compiled `RenderPanel.hpp`, `Workspace.cpp`, `LiveSession.cpp` and `LiveMethods.hpp`. |
| New unit tests | PASS | `tests/unit/export_mono_loudness.cpp` `[delivery]`: 7 cases, 16,226 assertions. Covers stereo fold `(L+R)/2`, in-phase level and out-of-phase cancellation, tiny/odd mono 24-bit WAV pad bytes on write and trim shortening, LUFS and peak targets by static gain, default `-1` dBTP ceiling, capped target, ceiling-only attenuation and no boost, silent/short/invalid refusal, collection refusal, cancellation preservation, and mono WAV/FLAC/OGG/MP3 output. |
| Existing export tests | PASS | `kj-tests [export]`: 31 cases, 16,591 assertions. |
| Old request byte identity | PASS | Before the stage change, the stage 1 package binary and the new binary rendered `--stereo --range 0 3840 --format pcm24 --dither --tail trim --silence-db -72 --report --loudness` from `evening-study.kj` to identical WAV SHA-256 `624bfc82495f323a69b3af7989a4eb438ad0ce5ac869560977f3f2699d511d4d` and identical JSON apart from the output name. `headless-delivery` keeps that hash. |
| New headless delivery workflow | PASS | `ctest --preset desktop-release -R '^headless-delivery$'`: checks mono fold report/header, odd mono 24-bit WAV layout, LUFS/peak/ceiling/capped reports, mono target, invalid refusals leaving files/folders untouched, and reference mono compatibility. |
| Independent meter (FFmpeg ebur128) | PASS | `ctest --preset desktop-release -R '^headless-loudness-meter$'` with FFmpeg 9.0.2 (`ebur128=peak=true`): stereo LUFS `-18.00` vs `-18.00`, true peak `-10.46` vs `-10.50 dBTP` (0.00 LU / 0.04 dB); mono LUFS `-18.00` vs `-18.00`, true peak `-7.45` vs `-7.50 dBTP` (0.00 LU / 0.05 dB); capped target `-8.54` vs `-8.50 LUFS`, `-1.00` vs `-1.00 dBTP` (0.04 LU / 0.00 dB). Tolerance 0.25. |
| Worker and shipped live schema | PASS | `go test ./...` in `services/mcp-worker` PASS including new `delivery_fields_test.go`; `KJ --write-live-tools services/mcp-worker/internal/tools/shipped.json` and `KJ --verify-live-tools` PASS. |
| Windows package build and clean extraction | PASS | Static package built (`KJ_STATIC_RUNTIME=ON`), archive `kj-headless-0.1.0-alpha.6-windows-x64.zip` SHA-256 `44b4cb728ad5ae51b82ef33ec2607d3745167b2ba202416f86e4a5f4259b16b3`. `tools/test-headless-package.ps1` PASS: checksums, notices, version, four examples and mono delivery twice with identical hashes. |
| Documentation check | PASS | `pwsh -File tools/check-docs.ps1` and `generate-agent-state.ps1 -Check` after regenerating the CLI usage. |
| Linux Release, ASan/UBSan and full CTest | NOT RUN locally | WSL is unavailable; PR CI runs Linux release, ASan/UBSan, Windows shards and package jobs. |
| Owner listening and game-engine loop | NOT RUN | No listening or game-engine import was done; all results are measurements. |

## Decisions and omissions

- `WaveExportOptions` appends `mono`, `target_lufs`, `target_peak` and `true_peak_ceiling`; default-constructed requests keep the old single-pass path and byte identity. `--tracks` and `--versions` refuse all delivery options before writing.
- Mono is `(left + right) / 2` after the master chain on one channel, in all four formats; 24-bit mono WAV writes the RIFF pad byte for odd data lengths. Targets use a measurement pass followed by a static-gain write pass; loudness and true peak are measured on the actual post-gain output. Silent or too-short loudness targets and silent peak/ceiling targets are refused with `invalid`; no limiter is added, so a target held back by the ceiling reports `targetCapped: true`.
- The desktop Delivery controls persist channel/target/ceiling separately; collection folders stay stereo and clear delivery fields. Live `export.wav` appends optional `mono`, `lufs`, `peak`, `truePeak` words and adds protocol fields only when used; MCP exposes them as `mono`, `target_lufs`, `target_peak`, `true_peak_ceiling`.
- Not covered locally: visual inspection of the new Render window controls, live desktop export with the new words through the UI, lossy decode checks beyond headers/extents (FFmpeg measurement checks decoded loudness), very long target renders, and owner listening.

## Reproduce

```powershell
cmake --preset desktop-release
cmake --build --preset desktop-release --target kj-headless kj-tests --parallel 3
ctest --preset desktop-release -R 'headless-delivery|headless-loudness-meter' --output-on-failure
.local/build/desktop-msvc/bin/kj-tests.exe "[delivery]"
.local/build/desktop-msvc/bin/kj-tests.exe "[export]"
```
