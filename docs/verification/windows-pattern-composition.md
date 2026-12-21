# Windows pattern composition verification

See the [pattern contract and owner walkthrough](../engineering/midi-patterns.md) and the [persistence gate](windows-project-recovery.md).

## Candidate

KJ 0.1.0-alpha.3 was built from clean revision `75fe11fc513cb668aef33b723e1ee1b1d65c6be4` in [PR #5](https://github.com/gabrielezed/kj-daw/pull/5). The integrated base is `0661b644cb3bed0deed52451970adc964816914e`. The candidate uses MSVC 19.44.35230 Release x64 on Windows 26200, SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja. Headless Debug verification uses WinLibs GCC 16.2.0.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/desktop-pattern-composition/kj-desktop_artefacts/Release/KJ.exe` | `d233a85f18a81af30f2a55eef06d719705cc83523d54d72580c19dcfd8defbad` |
| `.local/build/desktop-pattern-composition/bin/kj-headless.exe` | `769829b19641c834c7f08a7b93890e5b7a00ebe83665f5bcf5bb2f9b01fe8a09` |
| `tests/fixtures/evening-study.kj` | `9934cf88717c4b3f680d11453d8ec34b57f0ef46832c7cf48ddf5bb17bfb198c` |
| `tests/fixtures/harbor-signals.kj` | `30ed2cd89c8dafcfbf4566a518c1c73aa64fd79d80e7b0e6568839d3333bad97` |

## Results

| Check | Status | Evidence |
| --- | --- | --- |
| Release and Debug suites | PASS | MSVC Release CTest 8/8 and WinLibs GCC Debug CTest 6/6, including the process recovery suite. |
| Project model, history and occurrence work | PASS | Source and note validation, independent and linked ownership, removal with references, undo/redo and per-occurrence scheduling and work limits. |
| Desktop editor and repository fixture | PASS | Isolated JUCE component workflow creates, renames, edits and places an unplaced four-bar pattern, edits linked notes, chooses Make Unique, duplicates independently and saves/reopens. The bundled Harbor Signals fixture is an editable 16-bar arrangement. |
| Native input and visual capture | PASS | Win32 messages through a dedicated desktop at 96 DPI toggle the pattern dock and insert two notes. Inspected light 1280×800 and dark 850×600 at 200% component capture scale. |
| Migration and reference render | PASS | The candidate writes format 2 from the unchanged format 1 golden file. The reference render matches both the current migrated output and the pre-ARR MSVC render byte for byte, SHA-256 `705554914f88276f39901e48568d183eaff86f236cb491c2286e29a588296957`. |
| Independent Windows IPC and MCP | PASS | Both external sessions yielded the exact native component file, SHA-256 `5077af1d1fa2e2b62cb03294fd805d42d4a8250c760d31a37ccd61830129c99d`. Verified source and placement pages, invalid operation atomicity, undo/redo, and equal candidate and committed excerpt waveforms and measurements. |
| Adapter and audio feedback regression | PASS | 6 adapter unit tests, both independent SDK negotiation modes, every one of the 29 registered operations, and independent IPC/MCP transport and API-004 analysis runs. |
| Hardware reference playback | PASS | USB endpoint at 48 kHz, 480-frame blocks. Playback stayed active through linked source edits from IPC and MCP. Short previous-workflow regressions verified signal, plan replacement, seek, device restart and concurrent offline rendering. Kernel maxima during the offline run were 10 µs over 72 sampled callbacks for IPC and 11 µs over 74 for MCP. |
| Owner composition and recovery | NOT RUN | Owner playtest, audible musical acceptance, native multi-DPI transitions and recovery dialog acceptance remain separate. |
| Broader runtime and physical durability | NOT RUN | Endurance, cross-endpoint stress, jitter, underruns, OS crash, power loss and unusual filesystems. |

## Reproduce

Build from the MSVC x64 developer environment or WinLibs GCC shell as appropriate. The clean candidate used the existing pinned Catch2 and JUCE source caches. Logs and hashes are in `.local/reports/pattern-composition-75fe11f`. The desktop workflow writes `pattern-gui.kj` and both captures to `.local/build/desktop-pattern-composition/desktop-verification/run-3e3b5254ce1148bbb3a2629bb9b463d0`.

```powershell
cmake --preset desktop-release -B .local/build/desktop-pattern-composition
cmake --build .local/build/desktop-pattern-composition --parallel 8
ctest --test-dir .local/build/desktop-pattern-composition --output-on-failure
cmake --preset debug -B .local/build/pattern-debug
cmake --build .local/build/pattern-debug --parallel 8
ctest --test-dir .local/build/pattern-debug --output-on-failure
pwsh -NoProfile -File tools/check-docs.ps1
$exe = '.local/build/desktop-pattern-composition/kj-desktop_artefacts/Release/KJ.exe'
pwsh -NoProfile -File tools/test-native-midi.ps1 -Executable $exe -ReportDirectory .local/reports/pattern-native
```

From the former Python service directory with the locked adapter environment installed:

```powershell
$env:PYTHONPATH = (Get-Location).Path
$python = '../../.local/mcp-venv/Scripts/python.exe'
$build = '../../.local/build/desktop-pattern-composition'
$desktop = "$build/kj-desktop_artefacts/Release/KJ.exe"
$headless = "$build/bin/kj-headless.exe"
$gui = Get-ChildItem "$build/desktop-verification" -Filter pattern-gui.kj -Recurse |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
& $python -m unittest discover -s tests
& $python tests/conformance.py
& $python tests/pattern_workflow.py --desktop $desktop --gui $gui.FullName --reports ../../.local/reports/pattern-parity
& $python tests/live_workflow.py --desktop $desktop --headless $headless --reports ../../.local/reports/pattern-live
& $python tests/transport_workflow.py --desktop $desktop --reports ../../.local/reports/pattern-transport
& $python tests/render_analysis_workflow.py --desktop $desktop --headless $headless --reports ../../.local/reports/pattern-audio
```
