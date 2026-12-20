# Windows musical history verification

## Source and artifacts

December 20, 2026. Windows x64, MSVC 19.44, Visual Studio 17 2022 generator, JUCE 8.0.13, Catch2 3.8.1. [PR #35](https://github.com/gabrielezed/kj-daw/pull/35) merged at `ced51b0bb4dadc22f1cd167dda804c2d5cbf2d78` with the same tree as `a116fa7568105ba8c61c78583ef7f8ac8676ee32`. API-008 implementation `b1fec5aa0fd391a1db218a954412c4197c60a605`. Documentation follows separately.

| Artifact | SHA-256 |
| --- | --- |
| Clean production `.local/build/api008-b1fec5a/kj-desktop_artefacts/Release/KJ.exe` | `154176c3e1faafb8ba6aaafa59def45206c64ca814bc939c5ac97671a327e0c4` |
| Verification `.local/build/cov35/kj-desktop_artefacts/Release/KJ.exe` | `ac2133882c9b64ad3612aa6cd835e51e0f275872e41b4abcede9b4b5373dc469` |
| Bundled `after-hours.kj` fixture | `492c459cf57cb3f660bcb4ff536454cb9a20ea2d8c9bcd3daf357f6be956e078` |
| Local `.local/reports/api008/versions-5w6fab_f/measurements.json` | `f0c1d39f65ab5bbe0ab790ee714cdfff3530753fb1066f3a0b415c1f9072b529` |

Production was built in an unused directory with tests disabled and a clean Git tree. The verification executable includes isolated control fixtures. It is the binary exercised below. The package build is separate evidence.

## Reproduction

Use fresh output directories. Local dependency overrides pointed to extracted pinned JUCE and Catch2 sources in the verification directory. Omit the overrides with normal FetchContent access.

```powershell
$d = '.local/build/cov35'
cmake -S . -B $d -G 'Visual Studio 17 2022' -A x64 -DKJ_BUILD_DESKTOP=ON -DKJ_WARNINGS_AS_ERRORS=ON
cmake --build $d --config Release --parallel 8
ctest --test-dir $d -C Release --output-on-failure
& "$d/bin/Release/kj-tests.exe" '[coverage]'
pwsh -File tools/check-docs.ps1
$r = '.local/build/api008-b1fec5a'
cmake -S . -B $r -G 'Visual Studio 17 2022' -A x64 -DKJ_BUILD_DESKTOP=ON -DKJ_WARNINGS_AS_ERRORS=ON -DBUILD_TESTING=OFF
cmake --build $r --target kj-desktop --config Release --parallel 8
pwsh -File tools/build-evidence.ps1 -Configuration 'MSVC 19.44 x64 Release BUILD_TESTING=OFF' -Artifact "$r/kj-desktop_artefacts/Release/KJ.exe" -Output "$r/evidence.json"
$py = Resolve-Path .local/mcp-venv/Scripts/python.exe
Set-Location services/mcp
$env:PYTHONPATH = $PWD
& $py -m unittest discover -s tests
& $py tests/conformance.py
& $py tests/history_workflow.py --desktop ../../.local/build/cov35/kj-desktop_artefacts/Release/KJ.exe --reports ../../.local/reports/api008
```

## Results

- PASS #35. Windows Release CTest 24/24, four coverage cases and 534 assertions, PowerShell documentation and wiki lint. [Windows Debug and Linux CI](https://github.com/gabrielezed/kj-daw/actions/runs/50597380364) passed. The original Windows run failed because discovery excluded zero-valued flags. Registry corrections and the [assets workflow](../../services/mcp/tests/assets_workflow.py) now exercise distinct take gains, offsets, flag zero, first take selection, ungroup and removal preview. All 21 Sampler parameters and binding were configured, validated, observed and rendered with candidate/commit parity. Desktop save, reload, undo and redo passed.
- PASS API-008. Release CTest 24/24, including 12 desktop, five architecture and two persistence tests (labels overlap). [Fault injection](../../tests/integration/storage_faults.cpp) checked failed initial and subsequent checkpoint publication before moving the head. Adapter tests 8/8 and independent conformance passed. Ran the [CI workflows](../../.github/workflows/ci.yml) with Release paths for live, VST3, transport, pattern, timing, production, third provider, assets, history and Channel Rack. GUI/IPC/MCP pattern and timing files matched byte for byte.
- PASS [History workflow](../../services/mcp/tests/history_workflow.py). Two SDK clients paired over stdio with separate grants on a disposable desktop copy. The client inspected the arrangement, checkpointed Main and created Trial, renamed Pulse. One batch added MIDI at tick 720, tuned the sampler by seven semitones, automated pan and set track gain to −6.40 dB. The checkpoint candidate matched the committed mix. The Pulse checkpoint named Main's checkpoint as parent. The original file remained unchanged. After switching, reauthorizing and reopening, both heads survived. Removing Pulse retained its checkpoint, inspectable media and render. Opening that checkpoint created dirty working music with fresh undo.
- PASS negative checks. Ordinary write lacked history access. Reference management lacked replacement access. Unsaved project, stale revision, competing stale token, simulated pending editor, missing media, blocked staging, unprotected music and active reference deletion were rejected. Old client sessions failed after replacement.
- NOT RUN owner listening, physical input and DPI acceptance, large-history latency characterization and power-loss recovery during history publication. The listener and desktop authorization remain opt-in. The automated test grants access only in the verification fixture.

## Musical observation

Production stereo at 48 kHz, ticks 0–3840. All returned per-channel measurements and 32-bin waveforms matched on each repeated comparison. These are signal measurements, not an assertion of PCM byte identity or subjective quality.

| State | Left RMS dBFS | Right RMS dBFS |
| --- | ---: | ---: |
| Main, historical Main and restored Main | −30.77594 | −30.68035 |
| Pulse candidate, commit, stored and opened checkpoint | −33.56000 | −33.41085 |

The recorded Main checkpoint is `07b6431f72b94efc9614ec95ce0b160062a4b41de842351030ed0ce2e288ddae`. Pulse is `eb6de5b71b0915578b9342ab0b29e333655ef876df3745815f5def94c549743c`. Provenance includes creation time, so reruns have different IDs. [Contract](../specifications/08-version-control.md#live-musical-history-v1)
