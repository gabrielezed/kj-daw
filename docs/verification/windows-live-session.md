# Windows live session verification

## Reproduce

From an x64 MSVC developer environment with CMake, Ninja and PowerShell 7:

```powershell
cmake --preset desktop-release -B .local/build/desktop-live
cmake --build .local/build/desktop-live --parallel 6
ctest --test-dir .local/build/desktop-live --output-on-failure
$exe = '.local/build/desktop-live/kj-desktop_artefacts/Release/KJ.exe'
$headless = '.local/build/desktop-live/bin/kj-headless.exe'
$reports = '.local/reports/live-session'
pwsh -NoProfile -File tools/test-live-session.ps1 -Executable $exe -Headless $headless -ReportDirectory $reports
```

The test starts KJ and a separate PowerShell client against a synthetic project in a unique directory. It records protocol assertions, GUI component events, screenshots, saved files and hardware callback observations separately. Test builds enable the isolated verification mode. It uses a fresh fixture and a scripted consent decision. The normal application path requires a musician's decision. Hardware samples are measured before clearing output.

Use the [reference client walkthrough](../engineering/live-session.md) for a manual two-process run. Keep the owner MIDI acceptance and original piano-roll report in the [MIDI record](windows-midi.md).
