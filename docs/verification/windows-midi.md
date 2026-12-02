# Windows MIDI maturation verification

## Initial audit

On 2026-12-02, branch `codex/refoundation` had a clean worktree at `3d960a3f6db4259b1d8d912c7cb16abc83c1dc48`, matching its configured upstream. The shortcut targeted the MSVC Release build at `.local/build/desktop-editing/kj-desktop_artefacts/Release/KJ.exe`. Its SHA-256 `7cc95a09570ccacbcdc52f5b09f7e70993eafebb5d9f4b60f351e71ab4366ff1` matched the local provenance record. The demo fixture matched the tracked project.

The baseline synthetic check already placed and moved notes. The historical workflow required the Draw tool for single-click insertion; this baseline already inserted directly. The reported failure was not reproduced on the baseline component path. The observation remains open pending owner retest. The prior executable and shortcut backup are retained.

## Playtest build

- Source `48d1e3272d16101b40e55ddfab72dc0d036423f2`, clean at build. Product `0.1.0-alpha.2`, API and project format version 1.
- Windows x64 build 26200, MSVC 19.44 Release, SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4, Ninja. See the [toolchain setup](../agents/environment.md).
- `.local/build/desktop-midi/kj-desktop_artefacts/Release/KJ.exe` SHA-256 `ed180d4981aa91195a796846dd9aaff22d4d12f0d3344e09dc7485b627f4ee68`.
- `.local/build/desktop-midi/bin/kj-headless.exe` SHA-256 `64171d37e88b7f446be9750644433dcd3daad33934f71a2c49c8f1a10f2722a2`.
- Adjacent `evening-desktop.kj` SHA-256 `07f8b257abd1d13870913d36287524c33b10b74708ff87fb3f9ee7d57cb2167a`, identical to the tracked fixture.
- Local logs, screenshots, test project, WAV, `artifacts.json`, shortcut backup and `shortcut.json` are under `.local/reports/midi-playtest-48d1e32`. The shortcut target, working directory, `--demo` argument and target hash were verified by rereading the saved shortcut.

## Results

| Check | Status | Evidence |
| --- | --- | --- |
| MSVC Release build and CTest | PASS | 6/6 test groups. GUI commands and text API match across independent Session snapshots, IDs and history. Tests cover track and clip creation, clip move/resize/duplicate, note insertion, edge clamps, chord and group movement, overlap cycling, velocity, quantization, paste/delete, stale gesture, undo/redo, persistence and an 8192-note paint. |
| WinLibs GCC 16.2.0 Release headless | PASS | 5/5 test groups, including the programmatic registry, atomic failures, persistence and CLI workflow. |
| Win32 input | PASS | Mouse messages through the real JUCE peer at 96 DPI on a separate Windows desktop select an empty clip and insert two notes. Hit targets are asserted. |
| Offscreen visual inspection | PASS | Light and dark, populated and selected note captures, chord selection, velocity drag, and moved/resized clip. Logical sizes 1280×800, 1920×1080 and 960×640; output scales 100%, 150% and 200%. These are rendered snapshots. |
| Hardware endpoint | PASS | USB Sound Device, 48 kHz, 480-sample buffer. Callback verified audition and playback before muting output, plus changed amplitude, silence and restored signal after live velocity, delete and insert edits. Seek, pause, plan swap and stop passed. |
| Offline audio | PASS | Saved/reopened user-workflow fixture exported PCM16 mono at 48 kHz with 48,341 nonzero samples. WAV SHA-256 `9b4f95a2f993d21a8a100d1fb3b64d0f6957ff9a2655623fde11a50d0a6836c3`. |
| Failures on playtest artifact | No FAIL | Intermediate chord test used coordinates from the old viewport. It passed after deriving click points from the rendered note geometry. |
| Extra platform and device coverage | NOT RUN | Native keyboard focus and physical pointer capture, Windows high-DPI interaction, screen reader, clean-machine install, Linux sanitizers and callback deadline/device-switch profiling. |
| Owner playtest and original report closure | BLOCKED | Needs the owner and identified build. Current candidate native input test verifies only the dedicated harness. |

## Reproduce

The commands below assume an MSVC environment and paths relative to the repository. The audited build reused the verified pinned JUCE and Catch2 source directories under `.local/build/desktop-msvc/_deps`.

```powershell
cmake --preset desktop-release -B .local/build/desktop-midi
cmake --build .local/build/desktop-midi --parallel 5
ctest --test-dir .local/build/desktop-midi --output-on-failure
$kjExe = '.local/build/desktop-midi/kj-desktop_artefacts/Release/KJ.exe'
$kjReport = Join-Path $PWD ('.local/reports/midi-run-' + [guid]::NewGuid().ToString('N'))
foreach ($kjMode in '--build-info','--capture','--verify-ui','--verify-device') {
    $kjRun = Start-Process $kjExe -ArgumentList "$kjMode `"$kjReport`"" -Wait -PassThru -WindowStyle Hidden
    if ($kjRun.ExitCode) { throw "$kjMode returned $($kjRun.ExitCode)" }
}
pwsh -NoProfile -File tools/test-native-midi.ps1 -Executable $kjExe -ReportDirectory $kjReport
```

For GCC, follow the [environment setup](../agents/environment.md) and use `cmake --preset release -B .local/build/midi-gcc -DCMAKE_CXX_COMPILER=g++`, then build and run CTest in that directory.

Run `KJ Desktop` for an editable demo copy or start `KJ.exe` for a blank project. Check Help → About KJ and compare the commit. To validate from scratch, add a MIDI track, double-click an empty lane, and click twice at the same time position in different pitch rows. Shift-click to select both, drag the chord, edit velocity, press Q to quantize and verify undo/redo. Play, Save As, reopen and export WAV. If any step fails, record the exact input sequence and build identity for MIDI-001.
