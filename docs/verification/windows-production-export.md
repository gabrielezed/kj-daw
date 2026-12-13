# Windows production export verification

Baseline is the content of PATTERN-002 integrated in [PR #9](https://github.com/gabrielezed/kj-daw/pull/9) at `78ca1eab2a3154c0f15a13a384974bf8400bc9bb`. The previous executable comes from `66c8cc9d5c428000791f09ffbfc1f8f6550b9399`. [PATTERN-002 hashes](windows-channel-rack.md)

The [local export contract](../engineering/production-export.md) describes the native and CLI routes. The Python harness generates dense and sparse disposable projects from Yard Signal. It measures process working set and uses Python's WAV reader, an exact rational frame oracle and ffprobe when available. It compares retained and streaming bytes at 256- and 97-frame block sizes and 64 KiB and 4,094-byte write thresholds. It also checks excerpts, destination conflicts, insufficient-space prediction, bad and incomplete writes, process termination and cancellation. The native harness uses a dedicated Windows desktop, and the optional device probe uses silent output on the default endpoint.

```powershell
cmake --preset desktop-release -B .local/build/long-form-desktop
cmake --build .local/build/long-form-desktop --parallel 6
ctest --test-dir .local/build/long-form-desktop --output-on-failure
$build = '.local/build/long-form-desktop'
$desktop = "$build/kj-desktop_artefacts/Release/KJ.exe"
$headless = "$build/bin/kj-headless.exe"
$report = '.local/reports/long-form-export/repeat'
python tests/integration/long_form_export.py $headless "$build/bin/kj-export-probe.exe" tests/fixtures "$report/media"
./tools/test-native-midi.ps1 -Executable $desktop -ReportDirectory "$report/native"
& $desktop --verify-long-export-device "$report/media/production.kj" "$report/device"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/render_analysis_workflow.py --desktop $desktop --headless $headless --reports "$report/mcp"
```

Owner listening, native picker and overwrite acceptance, multi-DPI and screen-reader testing, endurance, OS crash and physical durability remain open. [Owner acceptance inventory](owner-acceptance.md)
