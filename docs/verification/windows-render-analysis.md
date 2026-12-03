# Windows render and analysis verification

See the [audio engineering contract](../engineering/render-analysis.md) and [native owner walkthrough](../engineering/mcp.md#compare-a-musical-proposal-with-the-active-revision).

## Reproduce

From the MSVC developer environment at repository root:

```powershell
cmake --preset desktop-release -B .local/build/desktop-render-analysis
cmake --build .local/build/desktop-render-analysis --parallel 6
ctest --test-dir .local/build/desktop-render-analysis --output-on-failure
pwsh -NoProfile -File tools/check-docs.ps1
```

From `services/mcp` with the locked adapter environment installed:

```powershell
$python = '../../.local/mcp-venv/Scripts/python.exe'
$desktop = '../../.local/build/desktop-render-analysis/kj-desktop_artefacts/Release/KJ.exe'
$headless = '../../.local/build/desktop-render-analysis/bin/kj-headless.exe'
& $python -m unittest discover -s tests
& $python tests/conformance.py
& $python tests/live_workflow.py --desktop $desktop --headless $headless --reports ../../.local/reports/render-analysis
& $python tests/transport_workflow.py --desktop $desktop --reports ../../.local/reports/render-analysis-transport
& $python tests/render_analysis_workflow.py --desktop $desktop --headless $headless --reports ../../.local/reports/render-analysis
```

The acceptance harness uses disposable copies of the tracked live-session fixture, private pipes and independent MCP SDK clients. Test-only checkpoints exercise GUI commands and scoped admission. The native consent dialog, independent interactive Codex approvals and owner acceptance require separate evidence.
