# Windows device provider verification

ARCH-001 corrects the native instruments and stereo mixer in [draft PR #7](https://github.com/gabrielezed/kj-daw/pull/7). The [provider guide](../engineering/device-providers.md) records the ownership, limits and exact third-provider registration and verification files. The [previous production record](windows-native-production.md) identifies the preserved comparison build at clean revision `5775cb597718c766a8a73842ffd60d1ddc64a504`.

## Candidate

KJ 0.1.0-alpha.5 was verified at clean revision `d20ba558c74bcac01486b4f3e97de93a6c35bf68`. Release used MSVC 19.44.35230, Windows SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja on Windows 26200 x64. Headless Debug used WinLibs GCC 16.2.0. The final change after the device architecture commit applies the workspace palette to generated boolean controls. Build manifests, CTest JUnit, external client logs, native input and USB probe results are under `.local/reports/arch-001-d20ba55`. The byte comparison outputs from the identical headless binary are retained under `.local/reports/arch-001-25792cf/comparison`.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/device-providers-desktop/kj-desktop_artefacts/Release/KJ.exe` | `bcb1ad252f21b8f93904d200727aafff8f25200042ce862115f28fa04e4364e4` |
| `.local/build/device-providers-desktop/bin/kj-headless.exe` | `b880cf267926d8bc51c749ab51e542df789bb2e97ea4f850490899a95aa8f333` |
| `.local/build/device-providers-debug/bin/kj-headless.exe` | `392184cf661a3dc59bf24111cf70e400d5bfe06ccc7153b964b461dd71d019dd` |

## Verification

| Check | Status | Evidence |
| --- | --- | --- |
| Build and dependency direction | PASS | MSVC Release 15/15 and GCC Debug 10/10. CMake direct-link assertions and the CTest source-boundary audit passed. The independent `kj-core-without-providers` binary reads, edits, saves and reopens project state with an empty catalog. |
| Third-provider extensibility | PASS | The isolated composition supplied a boolean, a continuous parameter and a sparse choice without changing generic modules to register the provider. The real JUCE instrument editor generated all three controls and showed the missing-device placeholder after replacement. The separate SDK client discovered the descriptor, published typed edits, queried state, rendered and checked the signal, and verified undo and redo. The normal desktop and headless catalogs contain the two production providers. |
| Device state and compatibility | PASS | Format 1–4 read and copy migration, format 5 validated writes, missing-provider state and opaque bytes through reopen and undo, restored output after provider reinstatement, and interrupted publication recovery. Legacy headless discovery responses matched byte for byte. Historical live workflows exercised the old profiles, and the previous adapter from `6e39b68` passed the production workflow with the corrected desktop. |
| Musical and production regression | PASS | Evening Study, Harbor Signals and Lantern Crossing historical mono PCM WAV and Copper Coast production stereo PCM WAV matched the preserved candidate byte for byte. The stereo SHA-256 is `96ac0c94d5a445d933f646519b033d2e8117a02d727e89f31389e9732b989c0f`. Reference oscillator, Poly Synth waveforms, envelopes, release and polyphony, audition, seek, track gain, pan, mute and solo, master gain, stereo meter and export, per-channel candidate and revision analysis, tempo and meter maps, and pattern and timing parity passed. |
| Desktop and authorization | PASS | Isolated JUCE control, keyboard, gesture and layout checks, shared undo/redo, save/reopen, real IPC and separate MCP clients. Captures include the generated editor and production workspace. The dedicated Win32 harness additionally toggled Patterns, selected a clip and inserted two notes at 96 DPI. Both SDK protocol modes, authorization and oversized-frame handling passed. |
| Short USB device probe | PASS | Observed signal, audition, seek, plan replacement, dense playback with live edits, offline coexistence and device restart. Callback execution times appear below. |
| Owner musical workflow and real Codex host approval | NOT RUN | Owner audition, listening, editing, export, approval and shared undo remain open. |
| Native production input and sustained operation | NOT RUN | Native instrument/mixer input, multi-monitor DPI, screen reader, audible transitions, endurance, OS jitter, hardware underruns, cross-endpoint stress and physical power-loss recovery remain separate checks. |

## Short callback comparison

The preserved and corrected desktop executables ran sequentially on the same default USB output at 48 kHz, 480 frames and two channels in silent observation mode. Each row uses the same scenario on both builds, including prescribed edits during playback. Callback timing has a 10,000 µs nominal deadline. Both builds reported zero deadline misses in this sample.

| Tracks / voices | Edit window | Baseline blocks | Baseline p50 / p99 / max (µs) | Corrected blocks | Corrected p50 / p99 / max (µs) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 / 4 | 900 ms | 90 | 26 / 52 / 52 | 92 | 20 / 35 / 35 |
| 8 / 32 | 900 ms | 93 | 203 / 262 / 262 | 91 | 144 / 215 / 215 |
| 16 / 64 | 2,400 ms | 240 | 409 / 484 / 487 | 241 | 293 / 387 / 388 |

## Reproduce

Configure separately with the pinned sources or the normal pinned downloads. Use an x64 MSVC developer environment for the desktop preset. Select a fresh report directory for each run.

```powershell
cmake --preset desktop-release -B .local/build/device-providers-desktop
cmake --build .local/build/device-providers-desktop --parallel 10
ctest --test-dir .local/build/device-providers-desktop --output-on-failure --parallel 3
cmake --preset debug -B .local/build/device-providers-debug
cmake --build .local/build/device-providers-debug --parallel 8
ctest --test-dir .local/build/device-providers-debug --output-on-failure --parallel 4
./tools/check-docs.ps1
$build = (Resolve-Path .local/build/device-providers-desktop).Path
$desktop = "$build/kj-desktop_artefacts/Release/KJ.exe"
$headless = "$build/bin/kj-headless.exe"
$reports = "$PWD/.local/reports/device-providers-repeat"
./tools/build-evidence.ps1 -Configuration 'MSVC Release' -Artifact @($desktop, $headless) -Output "$reports/build.json"
Start-Process $desktop -ArgumentList '--verify-production-device', "$reports/device" -WindowStyle Hidden -Wait
$env:PYTHONPATH = "$PWD/services/mcp"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/provider_workflow.py --desktop "$build/kj-provider-test-desktop_artefacts/Release/KJ Provider Verification.exe" --reports "$reports/provider"
& $headless render tests/fixtures/copper-coast.kj "$reports/copper-coast.wav" --stereo
```
