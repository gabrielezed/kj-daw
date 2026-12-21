# Windows live transport verification

## Candidate and evidence

KJ `0.1.0-alpha.2`, MSVC 19.44.35230 Release from clean `3c57cc2bda61a61d4a9528c3446d15cd759840d5`. Windows x64 build 26200, SDK 10.0.26100.0, JUCE 8.0.13, CMake 4.4.4 and Ninja 1.13.2. The adapter uses the existing locked Python 3.13 environment. Live IPC, the operation API and the project format remain independently at version 1.

| Artifact | SHA-256 |
| --- | --- |
| `.local/build/desktop-transport/kj-desktop_artefacts/Release/KJ.exe` | `31c64709b47cedd81c0bcdc4f3b67730c9796da6c79482f0a58ede11225639fa` |
| `.local/build/desktop-transport/bin/kj-headless.exe` | `c7bf71626fef9193a86d3b7d6088e1beff44dcea69cc2af38098c7ce4eeb411a` |
| Bundled and tracked `live-session.kj` | `0846022e814dcbcb913959ec221afa12deaf204cd158a9420ba07b8303657720` |

Evidence is in `.local/reports/transport-3c57cc2`. The IPC run is `ipc-6rz0slva`, the MCP runtime run is `mcp-s9o2ogsz`, and the previous MCP editing regression run is `mcp-xj0z4_1_`. The three previous MIDI, live and MCP executables still match their recorded SHA-256 values. The recorded user Desktop shortcut was absent, so launch the candidate by its explicit path.

| Check | Status | Evidence |
| --- | --- | --- |
| Core and desktop regressions | PASS | MSVC Release CTest 7/7, including the stale-callback publication unit check and the original PowerShell IPC test. The dedicated Win32 harness reran native MIDI insertion at 96 DPI. |
| MCP and compatibility | PASS | Adapter unit tests 5/5, independent legacy and modern SDK conformance, and previous MIDI MCP editing workflow. Unsupported runtime on an older binding and uncertainty without resend are covered by adapter tests. |
| Shared runtime | PASS | Direct IPC and MCP tested explicit and repeated controls, hardware progression, GUI Space and ruler, interleaved musical edit and undo, end and restart. In both paths the runtime sequence kept project snapshot, allocator, revision, dirty state, undo, redo and fixture bytes unchanged. |
| Scopes and failure handling | PASS | No-ticket and project-only control rejected, transport observer unable to seek or inspect the device, malformed and out-of-extent seeks rejected. Exact retained receipt never replayed Play after GUI Pause. Conflicting duplicate, revoked, expired and previous-session requests rejected. Cancelled or pending shutdown seeks did not publish. Empty project rejected Play. |
| Hardware callback | PASS | USB Sound Device at 48 kHz, 480-frame blocks and a nominal 10 ms deadline. The small fixture has one long tone and a three-note chord. IPC measured 52 active blocks at p50/p99/max 10/10/10 µs. MCP measured 52 active blocks at 9/10/10 µs. Zero blocks exceeded the nominal deadline in either run. These figures measure the callback kernel in a short silent run. They do not measure scheduling jitter, underruns or audible latency. |
| Codex discovery | PASS | A separate ephemeral Codex CLI listed the runtime tools and successfully called `kj_session_status`. Evidence is in `codex-runtime-events.jsonl`. |
| Interactive Codex and owner | BLOCKED | Interactive approval and the musician's consent/listening were unavailable in this run. The previous Codex playback prerequisite is the same tool-approval gate recorded in [MCP verification](windows-mcp.md). |
| Other coverage | NOT RUN | Native interaction with the new scoped dialog, multi-DPI testing of that dialog, forced audio initialization failure, switching between physical endpoints, dense/endurance runs and underrun measurement. Automated approval blocked the optional capture command. |
| Candidate failures | PASS | No failure in the cited final technical runs. |

## Commands

From the MSVC shell at repository root:

```powershell
cmake --preset desktop-release -B .local/build/desktop-transport
cmake --build .local/build/desktop-transport --parallel 6
ctest --test-dir .local/build/desktop-transport --output-on-failure
& .local/build/desktop-transport/kj-desktop_artefacts/Release/KJ.exe --demo
```

The observed run reused the pinned JUCE and Catch2 sources under `.local/build/desktop-msvc/_deps`. Use the [locked MCP environment](../engineering/mcp.md) and run these tests with `tools/test-mcp.ps1`.

```powershell
$python = '../../.local/mcp-venv/Scripts/python.exe'
$desktop = '../../.local/build/desktop-transport/kj-desktop_artefacts/Release/KJ.exe'
& $python -m unittest discover -s tests
& $python tests/conformance.py
& $python tests/transport_workflow.py --desktop $desktop --reports ../../.local/reports/transport
```

The runtime test launches separate synthetic KJ processes for direct IPC and MCP. Each copies the tracked fixture. It exercises authentic named-pipe admission and stdio SDK communication. Scripted consent, clock advancement and held dispatch exist only in the verification mode. The device run measures a small fixture on an actual callback, then clears the output to avoid audible playback. Owner listening and interactive Codex approval are independent checks.
