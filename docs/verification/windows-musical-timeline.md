# Windows musical timeline verification

The [timing contract](../engineering/timing-maps.md) defines acceptance criteria and an owner walkthrough. TIME-001 starts from integrated PR #5 at `c94744403e8fa7231e6a3eba515b1956ac18c672`. The timing candidate uses new build directories and retains prior accepted executables and fixtures.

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

From `services/mcp`, run the independent external clients after the desktop suite:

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
