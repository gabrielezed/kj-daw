# Windows MCP verification

## Commands

Install the [locked service environment](../engineering/mcp.md). Build the Windows Release desktop in an isolated build directory. From `services/mcp`, run:

```powershell
$python = '../../.local/mcp-venv/Scripts/python.exe'
& $python -m unittest discover -s tests
& $python tests/conformance.py
& $python tests/live_workflow.py `
    --desktop '../../.local/build/desktop-mcp/kj-desktop_artefacts/Release/KJ.exe' `
    --headless '../../.local/build/desktop-mcp/bin/kj-headless.exe' `
    --reports '../../.local/reports/mcp'
```

The SDK client is a separate process from each adapter and desktop instance. The desktop harness copies a tracked synthetic fixture into a fresh evidence directory. Scripted approval, blocking checkpoints and an accelerated permission clock are confined to its test mode. The normal Session menu requires the musician's decision. Component keyboard and drag events, a silent hardware callback, and independent Codex behavior are separate evidence.
