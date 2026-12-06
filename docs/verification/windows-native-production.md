# Windows native production verification

INST-001 and MIX-001 use the integrated TIME-001 baseline `96fd333c5428a7cd13a5818153e497524ade6b23`. Review the two implementation checkpoints in [draft PR #7](https://github.com/gabrielezed/kj-daw/pull/7). The [desktop walkthrough](../engineering/native-production.md#desktop-walkthrough) uses the bundled Copper Coast fixture. Benchmarks and owner acceptance have separate gates.

## Candidate

KJ 0.1.0-alpha.5 was built from clean revision `7c39e1bdf9cfc500a190d015b221280471fc7c48`. Release used MSVC 19.44.35230, Windows SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja on Windows 26200 x64. Headless Debug used WinLibs GCC 16.2.0. Build manifests, CTest JUnit, external-client logs, device results and WAV comparisons are retained locally under `.local/reports/native-production-7c39e1b`.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/native-instruments-desktop/kj-desktop_artefacts/Release/KJ.exe` | `88a7d29cae83206bb7a4511f5b7c81b8db472e16f95cc03133763e752cd55ba6` |
| `.local/build/native-instruments-desktop/bin/kj-headless.exe` | `4db050cc90efbc4c7c1e730def9b9b0861e88d48f60b2860cd104e453201c43f` |
| `.local/build/native-instruments-debug/bin/kj-headless.exe` | `f7ec442df73e8a5e155d7cbc183d8db701887ea8e97f5b268b4dfa6ea05e5bab` |
| `tests/fixtures/copper-coast.kj` | `f3a9057d7b33f5be0de37d35a5263220438ef5f85742cf25cea5460aff37d9c2` |
| `copper-coast.wav` (48 kHz stereo PCM16, 859,634 frames, 3,438,580 bytes) | `96ac0c94d5a445d933f646519b033d2e8117a02d727e89f31389e9732b989c0f` |

## Results

| Check | Status | Evidence |
| --- | --- | --- |
| Strict Release and Debug suites | PASS | MSVC Release 11/11 and GCC Debug 7/7. Independent rational timing oracle, musical transactions, signal, headless and recovery checks passed. |
| Instrument and mix numerics | PASS | Known 440 Hz phase, four distinct waveforms, velocity, ADSR, overlap, retrigger boundary and 64-voice admission through release. Exact excerpt/whole PCM slices, independent gain/pan expectations, solo and mute precedence, headroom and 5 ms interpolation. |
| Persistence and reference comparison | PASS | Format 4 validation, history and reopen. Process-interruption candidate includes tempo/meter, instrument, pan and master gain. Copy migrations preserve the original project and mono WAV. Evening Study, Harbor Signals and Lantern Crossing WAVs are byte-identical to the TIME-001 Release build. Their SHA-256 values are `705554914f88276f39901e48568d183eaff86f236cb491c2286e29a588296957`, `e8bcb57a5327eaa1e43a96d475169749f4fb62f937633809057807257079efa5`, and `af7746f8a453e85ec2e5d17d38de8347e6b729abcc4ddadb19b3e6098ae548a7`. |
| Stereo PCM and analysis | PASS | RIFF field and payload checks, left/right order, two samples per frame, independent per-channel RMS, peak, rail counts and aligned bins. Stereo reservation rejects a second 120-second full 192 kHz job under the aggregate cap. Candidate and commit produce identical production PCM in the C++ test. Copper Coast peaks are 0.247230 and 0.219031 and RMS is 0.054484 and 0.052712, left and right respectively. Both channels have zero over-range and rail counts. |
| Desktop instrument and mixer | PASS | Isolated JUCE controls changed type, waveform, release, track gain, pan, mute, solo and master. The fader drag committed one edit. Keyboard gain step, Ctrl+M, horizontal navigation, GUI/API state parity, undo/redo, save/reopen and stereo WAV passed. Actual hard-left meter observed left signal and zero right. Captures under `.local/build/native-instruments-desktop/production-verification/run-ba5b471d4fce49388b9adcebd31ca4d2` show the editor and mixer in light at 1280×800 and the mixer in dark at 850×600 with a 200% component scale. |
| Independent production MCP | PASS | Separate SDK clients and desktop, 44/37 operation profiles, read-only permission denial, instrument edits, baseline and candidate analysis, candidate isolation, routed live meter after commit, matching candidate/committed channel measurements, actual mixer controls and GUI undo. Left/right RMS changed from 0.064901/0.059090 to 0.056051/0.044581 under the candidate edits. |
| Installed adapter and legacy live regressions | PASS | Six adapter unit tests, independent SDK negotiation for both supported modes, oversized-frame handling, and legacy live, transport and render-analysis workflows over real Windows IPC and MCP. |
| Pattern, timing and native input regression | PASS | Pattern and timing produced byte-identical GUI/IPC/MCP files. Dedicated Win32 desktop at 96 DPI exercised the native patterns toggle, clip selection and two note insertions without physical pointer movement. |
| Owner musical and Codex host acceptance | NOT RUN | Owner editing, listening and publication, real Codex host tool approval, and owner-mediated undo. Prior MIDI, pattern, recovery and timing acceptance remain independent. |
| Multi-DPI, accessibility and durability | NOT RUN | Native instrument/mixer DPI transitions, screen-reader use, sustained device endurance, underruns, scheduling jitter, physical power loss and unusual filesystems. |

## Short device probe

The test used the default USB output in silent observation mode, 48,000 Hz, 480-frame blocks and two channels. The callback processing deadline was 10,000 µs. The probe holds four notes per track and rotates through the four oscillator types. It runs gain, pan, mute, solo, waveform and tempo changes, seeks, offline coexistence at 192 kHz and a device restart. It measures callback execution time. OS scheduling jitter, underrun counters, process memory residency, cross-endpoint stress and audible quality were not measured.

| Tracks | Sustained voices | Edit window | Blocks | p50 (µs) | p99 (µs) | Max (µs) | Deadline misses |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 4 | 900 ms | 90 | 26 | 41 | 41 | 0 |
| 8 | 32 | 900 ms | 90 | 200 | 261 | 261 | 0 |
| 16 | 64 | 2,400 ms | 240 | 402 | 489 | 490 | 0 |

## Reproduce

Configure separate output directories and use an x64 MSVC developer environment for the desktop. Use the pinned JUCE and Catch2 source directories or the normal pinned downloads. Supply an installed Python to CMake for the timing oracle.

```powershell
cmake --preset desktop-release -B .local/build/native-instruments-desktop
cmake --build .local/build/native-instruments-desktop --parallel 10
ctest --test-dir .local/build/native-instruments-desktop --output-on-failure --parallel 3
cmake --preset debug -B .local/build/native-instruments-debug
cmake --build .local/build/native-instruments-debug --parallel 8
ctest --test-dir .local/build/native-instruments-debug --output-on-failure --parallel 4
pwsh -NoProfile -File tools/check-docs.ps1
$build = (Resolve-Path .local/build/native-instruments-desktop).Path
$desktop = "$build/kj-desktop_artefacts/Release/KJ.exe"
$headless = "$build/bin/kj-headless.exe"
$reports = "$PWD/.local/reports/native-production-repeat"
Start-Process $desktop -ArgumentList '--verify-production-device', "$reports/device" -WindowStyle Hidden -Wait
$env:PYTHONPATH = "$PWD/services/mcp"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/production_workflow.py --desktop $desktop --headless $headless --reports "$reports/mcp"
& $headless render tests/fixtures/copper-coast.kj "$reports/copper-coast.wav" --stereo
& $headless analyze tests/fixtures/copper-coast.kj --stereo
```
