# Windows desktop verification

Run date 2026-12-01. Starting source `e6060101b2c286ef065d220fe97235e2b4df729f`. Tested source `8d966fce519c2cfd564ab578a969331f5ee79fda`, clean. Windows 11 Pro x64 build 26200, MSVC 19.44.35230 (VC tools 14.44.35207), Windows SDK 10.0.26100.0, CMake 4.4.4 and Ninja 1.13.2. The independent headless check retained WinLibs GCC 16.2.0.

## Results

| Status | Check | Evidence |
| --- | --- | --- |
| PASS | JUCE desktop Release build | Pinned JUCE 8.0.13 archive. Direct dependencies are GUI basics and audio devices. The executable imports Windows and MSVC runtime DLLs and keeps the demo fixture beside it. |
| PASS | Windows MSVC Release CTest | 6/6 groups. Catch2 separately reports 13 cases and 81 assertions. |
| PASS | Windows WinLibs Release headless | 5/5 CTest groups. JUCE is disabled in this configuration. |
| PASS | Desktop editing integration | Synthetic mouse events through JUCE editor components created a project, track, clip and note; moved a clip between tracks; verified resize, velocity, cancellation and single-revision drag; exercised duplicate, undo/redo and tempo; saved and reopened the same project; then exported WAV. The large fixture painted 8,192 real notes across 32 tracks. |
| PASS | Offline export metadata | ffprobe identified the GUI workflow output as mono PCM16, 48 kHz, 130,415 sample frames. |
| PASS | Windows device callback | USB audio endpoint, 48 kHz, 480-sample blocks. The actual hardware callback synthesized non-zero samples before muting the test output. Seek, pause, plan replacement and stop advanced or reset the callback-derived playhead as expected. |
| PASS | Workspace image review | Actual JUCE workspace component rendering inspected for light, dark, empty, selected-note inspector, velocity gesture and compact layout. Fixed dark-field contrast, text encoding, tempo labeling, track density, piano framing and horizontal navigation following the first captures. |
| PASS | Shortcut metadata | `KJ Desktop.lnk` on the owner desktop points to the built executable and passes `--demo`. |
| FAIL | Final execution | None. Earlier configure with MinGW was explicitly rejected by JUCE. The final desktop build uses MSVC without changing the existing WinLibs setup. |
| NOT RUN | Native interaction and DPI acceptance | No active owner workspace was driven with keyboard or mouse. Native file dialogs, screen readers and physical 100/150/200% DPI transitions still need acceptance. Capture scale exercised the same component paint/layout without native window chrome. |
| NOT RUN | Audio acceptance beyond smoke | No audible owner listening, device-switch matrix, long-running deadline run, allocator instrumentation or underrun profiling. Hosted CI was updated but not run for the local commit. |

## Reproduce

Run from the [desktop toolchain environment](../agents/environment.md). The offscreen and silent modes use no owner projects or saved UI preferences.

```powershell
cmake --preset desktop-release
cmake --build --preset desktop-release --parallel 6
ctest --preset desktop-release --output-junit "$PWD/.local/reports/desktop-msvc-results.xml"
$kj = ".local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe"
Start-Process $kj -Wait -ArgumentList @('--capture', "$PWD/.local/screenshots/desktop-final")
Start-Process $kj -Wait -ArgumentList @('--verify-device', "$PWD/.local/reports/desktop-device-final")
& $kj --demo
```

The desktop workflow CTest uses `--verify-ui` and stores a result in `.local/build/desktop-msvc/desktop-verification/workflow.txt`. The two independent screenshot/device modes write `capture.txt` and `device.txt` in their corresponding output directories. Metadata and hashes are in `.local/reports/desktop-provenance.json`. Screenshots include 1280 × 800 and 1920 × 1080 at scale 1, 1280 × 800 at scale 1.5, and 960 × 640 compact at scale 2, producing 1920 × 1200 and 1920 × 1280 respectively.

| Artifact | SHA-256 |
| --- | --- |
| KJ.exe | `bb3c5901c8b2818fef483c98ebc57aac91b61ab69edc727c4fa80d73b7669e0d` |
| Desktop workflow WAV | `4b4c370cb5e349884a2b0ce85ef2a208ed14886273f5073554e15e6ba5741447` |
| Light workspace capture | `19dfeabfd645b4784e8a1a94d06c9adaec7bfdb67efe2e442d276aaf4aa02680` |
| Dark workspace capture | `41512b672dc54da89d5eb490b165daebd066ff3a67da0fce5feb6a110f4e13fc` |

This baseline is ready for an owner MIDI workflow playtest. Focus that playtest on transport control, note precision, layout changes, native dialog safety and audible playback. The separation between playback-plan synthesis and the offline renderer, single global tempo and 4/4 ruler, and limited reference instrument remain deliberate boundaries of this slice.
