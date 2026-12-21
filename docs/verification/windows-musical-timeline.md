# Windows musical timeline verification

The [timing contract](../engineering/timing-maps.md) defines acceptance criteria and an owner walkthrough. [PR #6](https://github.com/gabrielezed/kj-daw/pull/6) integrated TIME-001 at `96fd333c5428a7cd13a5818153e497524ade6b23`. The evidence below covers the pre-integration candidate and retains prior accepted executables and fixtures.

## Candidate

KJ 0.1.0-alpha.4 was built from clean revision `7309514f52e41c12b923f1b78608239f2de203de`. The Release build used MSVC 19.44.35230, Windows SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja on Windows 26200 x64. The headless Debug verification used WinLibs GCC 16.2.0. Provenance, test logs, captures and audio outputs are retained under `.local/reports/musical-timeline-7309514` and the two build directories.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/desktop-musical-timeline/kj-desktop_artefacts/Release/KJ.exe` | `067ae39a58bb23876ce00efd61d169d38c4bbf981abf9bd3579bb730fe1c0604` |
| `.local/build/desktop-musical-timeline/bin/kj-headless.exe` | `b05e00fab2bcaf6801626108447bf721ea632b1922bb56a0c796af93c1ac2032` |
| `tests/fixtures/lantern-crossing.kj` | `3a346b5e4041875c7abd7e25475cdb22fb7ac40eadcd98304aacefaba387e0be` |
| `lantern-crossing.wav` (48 kHz mono PCM16, 899,143 frames) | `af7746f8a453e85ec2e5d17d38de8347e6b729abcc4ddadb19b3e6098ae548a7` |

## Results

| Check | Status | Evidence |
| --- | --- | --- |
| Release and Debug suites | PASS | MSVC Release 10/10 and GCC Debug 7/7. |
| Independent rational conversion | PASS | 28,612 exact sample and millisecond endpoint comparisons and 57,224 inverse checks across seven maps and three sample rates. Includes one-tick segments, shared-frame ticks and the 1-billion-tick bound. |
| Desktop timing workflow | PASS | Synthetic JUCE interactions opened the conductor, edited initial BPM and timing points, moved a point by exact ticks, navigated by keyboard, verified effective BPM, 6/8 and integrated elapsed time, used undo/redo and reopened an equal project. Captures at 1280×800 light and 850×600 dark at 200% component scale. |
| Format 3 recovery and historical WAVs | PASS | Interrupted candidate publication and recovery copy validate both timing maps. Golden format 1 Evening Study and format 2 Harbor Signals preserve the source bytes and produce identical WAVs against their copies migrated to format 3 and the preceding Release binary. WAV hashes are `705554914f88276f39901e48568d183eaff86f236cb491c2286e29a588296957` and `e8bcb57a5327eaa1e43a96d475169749f4fb62f937633809057807257079efa5`. |
| Windows IPC and independent MCP timing | PASS | Both clients produced the exact desktop file, SHA-256 `c5ba4465b1f8e7e4abaab3cb698437f0c360a01746d0e49526e9117f60846b97`. Verified unsaved queries, preview, scope denial, stale revisions, ordered point IDs, seek, updated desktop display, history and save/reopen. Candidate and committed ranges, waveform bins and measurements agreed. |
| MIDI and transport regressions | PASS | Pattern GUI/IPC/MCP byte parity, adapter unit and SDK negotiation tests, isolated Win32 input at 96 DPI, runtime controls, device restart and project replacement. The independent MCP compatibility harness matched all 37 discovered schemas and exercised every operation through preview. |
| Active plan edits and offline coexistence | PASS | USB endpoint, 48 kHz, 480-frame blocks. Stepped map insertion, point movement and removal, meter edit, undo/redo and restart retained position under the new plan. In the two short timing runs the callback kernel maximum was 10 µs over 12 and 13 sampled blocks. A 192 kHz candidate used its own tempo map and rendered 21,120,000 frames during live playback and committed tempo change. Direct IPC and MCP concurrent-render runs reported kernel maxima of 10 µs over 77 samples each. |
| Owner musical acceptance and native multi-DPI | NOT RUN | Owner playtest, listening for audible artifacts, real multi-monitor scaling and screen-reader verification remain open. |
| Broader RT-001 and physical durability | NOT RUN | Sustained dense live sessions, latency, jitter, underruns, cross-endpoint stress, OS crash, power loss and unusual filesystems. |

In the Release oracle probe, the 4,096-point alternating map took 0.60 ms to prepare and 0.90 ms to prepare its full two-voice plan. The random 4,096-point map took 34.62 ms and 34.71 ms respectively. On the random map, 100,000 forward lookups took 4.92 ms and 100,000 inverse lookups took 4.45 ms. These are individual synthetic observations. Exact preparation runs on control or a worker. The callback uses the prepared integer index.

## Reproduce

From an x64 MSVC developer environment, configure Release with the pinned JUCE and Catch2 dependencies. Specify an installed Python 3 interpreter for the rational oracle. Use separate work directories for verification and approved artifacts.

```powershell
cmake --preset desktop-release -B .local/build/desktop-musical-timeline
cmake --build .local/build/desktop-musical-timeline --parallel 8
ctest --test-dir .local/build/desktop-musical-timeline --output-on-failure
ctest --test-dir .local/build/desktop-musical-timeline -R timing-rational-oracle -V
pwsh -NoProfile -File tools/check-docs.ps1
```

In the separate WinLibs GCC environment, configure and run the Debug tests in `.local/build/timeline-debug`. CTest covers both historical formats, format 3 faults during recovery, reference WAV parity, exact endpoint conversion, range rendering and the conductor interaction workflow.

From the former Python service directory, run the independent external clients after the desktop suite:

```powershell
$env:PYTHONPATH = (Get-Location).Path
$python = '../../.local/mcp-venv/Scripts/python.exe'
$build = '../../.local/build/desktop-musical-timeline'
$desktop = "$build/kj-desktop_artefacts/Release/KJ.exe"
$headless = "$build/bin/kj-headless.exe"
$gui = Get-ChildItem "$build/timeline-verification" -Filter timeline-gui.kj -Recurse |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
& $python tests/timing_workflow.py --desktop $desktop --gui $gui.FullName --reports ../../.local/reports/timeline-parity
& $python tests/render_analysis_workflow.py --desktop $desktop --headless $headless --reports ../../.local/reports/timeline-audio
```

The rational oracle uses Python `Fraction` with integer endpoints at 8,000, 44,100 and 192,000 Hz, compares exact millisecond and sample frames, and independently checks the selected inverse tick and its successor. The dense cases include 4,096 points with alternating extremes and random milli-BPM across the supported range. The probe also reports separate index, plan and forward/inverse lookup times. These short software timings do not establish device deadlines.

## Acceptance boundary

Native DPI transitions, screen-reader use, audible transitions, sustained dense playback, endpoint stress and the owner playtest are separate from synthetic component captures, independent external runs and short device observations. The physical recovery boundary is unchanged.
