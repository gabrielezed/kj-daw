# Cloud continuation of UX-002 and MIX-002

Branch `claude/cloud-continuation`, stacked on `claude/project-thread-l6hkr6` (PR #16, d44c74f). It starts from the owner's preserved local checkpoint 6d4c61f and completes the three owner requests of December 19, 2026: zoom around the play cursor, one KJ entry in the taskbar and Alt+Tab, and automatic VST3 discovery without approval ([ADR-030](../decisions/0030-automatic-plugin-discovery.md)).

| Commit | Change |
| --- | --- |
| a6327cc | Zoom around the play cursor, completing checkpoint 6d4c61f. GCC 13 range-loop warning fix in `tests/unit/editing.cpp`. |
| 77f7309 | Owned floating windows (`modules/ui/core/FloatingWindow.*`). |
| 5b78109 | Automatic discovery (`providers/vst3/library.hpp`) and `DeviceOffers`. |

## Cloud results

Ubuntu 24.04 x64 container, GCC 13.3.0, CMake 3.28.3, Ninja, JUCE 8.0.13 and Catch2 3.8.1 cloned from their release tags because the network proxy refused `codeload.github.com` (passed with `FETCHCONTENT_SOURCE_DIR_*`). Source 5b78109, clean tree. No artifact from this environment is a release candidate, so no hashes are recorded.

| Check | Command | Result |
| --- | --- | --- |
| Strict headless build | `cmake --preset debug`, `cmake --build --preset debug` (`-Werror`) | PASS |
| Headless tests | `ctest --preset debug` | PASS 11/11, including the new zoom and `DeviceOffers` unit cases |
| Linux desktop build | `cmake -DKJ_BUILD_DESKTOP=ON -DKJ_WARNINGS_AS_ERRORS=ON`, Debug | PASS |
| Linux desktop tests under Xvfb | `xvfb-run -a ctest` | PASS 15/15: `desktop-workflow`, `production-desktop-workflow` (now also checks the FX chain window has no taskbar flag and that zoom keeps the cursor pixel), `asset-desktop-workflow`, `channel-rack-desktop-workflow` and the headless suite |
| Windows-only sources | `x86_64-w64-mingw32-g++ -std=c++20 -fsyntax-only` on `providers/vst3/host.cpp`, `scanner.cpp`, `apps/desktop/main.cpp`, `modules/ui/core/FloatingWindow.cpp`, `modules/ui/workspace/Workspace.cpp` and `tests/vst3/verification.cpp`, with JUCE's MinGW guard disabled in a scratch copy | PASS (syntax and types only, not MSVC) |
| Documentation | `pwsh -File tools/check-docs.ps1` (PowerShell 7.7.1) | PASS, 904 relative links |
| MSVC build, VST3 fixtures, live and MCP suites | `ctest --preset desktop-release` | NOT RUN: needs Windows and MSVC |

## Local Windows checks

Historical pre-merge checklist. See [December 19 follow-up](../verification/windows-mix-foundation.md). Use disposable profiles and fixture binaries for all destructive scenarios. Record each as PASS, FAIL, NOT RUN or BLOCKED.

1. Build `desktop-release` and run `ctest --preset desktop-release`. Expect all tests, including `vst3-abi-workflow`, `vst3-effect-workflow`, the live suite and `production-desktop-workflow`, to pass.
2. Zoom. Click in the arrangement to place the yellow cursor, then Ctrl+wheel up and down: the cursor stays at the same screen position. Scroll so the cursor is off screen and zoom: it is centred. Repeat with the + and − buttons, View > Zoom and in the piano roll, inside a clip and during pattern preview.
3. One window. Open two FX chains' plug-in editors, an instrument editor, Audio Settings, an alert (for example New Project with unsaved changes) and a file dialog. The taskbar and Alt+Tab show one KJ. Floating windows stay above KJ when the main window is clicked, minimise and restore with it, can be moved outside it, and keep a normal title bar. Check at 100 % and 150 % scaling and on two monitors.
4. Automatic discovery. Use an isolated empty cache, start KJ and watch the status bar: the scan finishes with "N plug-in(s) ready". Restart: the second start reports the same count much faster because unchanged modules are not scanned. Add FX lists Pro-R 2 and other FabFilter effects under Plug-ins; choosing one loads and inserts it. Track Instrument and the Channel Rack list instruments the same way.
5. Projects. Save a project with VST3 effects and an instrument, restart KJ and open it: the plug-ins load without any dialog and play. Withhold one fixture plug-in in the isolated copy, rescan and open again: its slot keeps its state and the report names nothing incorrectly.
6. Folders and report. Track > Plug-ins > Add Plug-in Folder with a folder outside the installed locations, Rescan Plug-ins and Scan Report. A deliberately broken `.vst3` appears under "Rejected by the scanner" without stopping KJ.
7. Listening. With Pro-R 2 on an audio track at a long decay, play and confirm the reverb is audible in playback and in Export Stereo WAV. The earlier report of an inaudible reverb (December 19, 2026) is not reproduced and not addressed by this branch.

## Limits

Choosing a plug-in or opening a project that uses one now runs its code in KJ without asking. The catalog loads at most 32 instrument and 64 effect classes per session. A plug-in updated while KJ runs needs a restart. Plug-in latency compensation and DSP reset on seek remain open from PR #16.
