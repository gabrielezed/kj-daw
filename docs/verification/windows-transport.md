# Windows live transport verification

Build `desktop-release` in an isolated build directory with CMake, MSVC and the pinned JUCE and Catch2 dependencies. Run the existing CTest suite. Use the [locked MCP environment](../engineering/mcp.md) and run these tests from `services/mcp`.

```powershell
$python = '../../.local/mcp-venv/Scripts/python.exe'
$desktop = '../../.local/build/desktop-transport/kj-desktop_artefacts/Release/KJ.exe'
& $python -m unittest discover -s tests
& $python tests/conformance.py
& $python tests/transport_workflow.py --desktop $desktop --reports ../../.local/reports/transport
```

The runtime test launches separate synthetic KJ processes for direct IPC and MCP. Each copies the tracked fixture. It exercises authentic named-pipe admission and stdio SDK communication. Scripted consent, clock advancement and held dispatch exist only in the verification mode. The device run measures a small fixture on an actual callback, then clears the output to avoid audible playback. Owner listening and interactive Codex approval are independent checks.
