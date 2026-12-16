# Windows retained processor verification

Historical checkpoint. See [subsequent lifecycle and MCP verification](windows-processor-lifecycle.md).

[Draft PR #11](https://github.com/gabrielezed/kj-daw/pull/11) follows the approved EXPORT-001 merge at `6ec7e37f055602f7d40654243c98156260f6d6f2`. Clean source `c8913f5300a9c10c29ff966b613fedcd7dc2e6d9`, Windows x64, MSVC 19.44 Release, GCC 16.2 Release, JUCE 8.0.13. No new dependency. [Contract and unresolved gate](../decisions/0021-retained-processors.md)

| Artifact | SHA-256 |
| --- | --- |
| MSVC KJ.exe | `116fe72c565f6d2ca8ac6e6cd9ad7d5b2689f23d0c3e22a01c7aef9fc472b770` |
| MSVC KJ Provider Verification.exe | `83feefe9fb88ca012661708809b58b5cdb2376fd38c6206d3a617d0fc5842083` |
| MSVC kj-headless.exe | `feaf405b5cd5c0c4c6d50f9b0eba81cf889ca40e5390d07f184acfe7298c2087` |
| GCC kj-headless.exe | `d73a5a1112dcb5a0a13944190cc52e0586c91bc5549efdb01b248bd405bfa35b` |
| Fixture memory.wav | `e487ccb93e7be31ace0c646f6cf002553528e6a16caa4184841049c3fd99e886` |

## Results

- PASS 18/18 MSVC and 11/11 GCC CTest groups. Both include provider-free linking, source boundaries, existing third-provider and resource tests, long-form publication, storage recovery and audio compatibility. MSVC also exercises the descriptor editor and live desktop. An initial run after a host restart could not start the cached PowerShell path. Reconfiguring with refreshed KJ_PWSH and KJ_RECOVERY_PWSH paths restored all groups.
- PASS native WAV parity for formats 1–7 against the preserved EXPORT-001 golden SHA-256 values. Run the MSVC headless render command on Evening Study, Harbor Signals and Lantern Crossing in historical mono and Copper Coast (both versions), After Hours and Yard Signal with `--stereo`. Yard Signal reported 152,576 processing scratch bytes with `--report`. The output buffer remains 65,536 bytes.
- PASS retained test provider. Paired overlapping notes, same-frame release before attack, stepped tempo, linked pattern lanes, muted continuity, pan, independent instances, reset, invalid delay and tail, combined polyphony limit, cancelled preparation, parameter transaction, preview, serialized reopen and missing-provider rejection. At 48 kHz the seven-frame delay is compensated. The first attack at frame 25 produced PCM16 (6553, -3277). A 97-frame mix matched a 256-frame render. The 23,950-frame excerpt starting at frame 12,050 matches the full render after pre-roll.
- PASS isolated silent USB probe, stereo 48 kHz, 480-frame device block, nominal deadline 10 ms. One live processor, 80 consecutive half-second linked clips, four events per second on average. 1,606 callback kernel observations in microseconds, p50 7, p99 13, maximum 18, zero above deadline. A deliberately stalled construction was superseded. The next preparation took 2,009 µs including timer polling after releasing the stall. Pan update took 9 µs without rebuilding. Structural submission took 56 µs. The cursor advanced through a 200 ms artificial stall and replacement was observed after 202,100 µs. Retirement was already observable on return from publication, below the subsequent polling timer resolution. Four instances constructed and destroyed across supersession, live, concurrent export and replacement. No callback destruction observed.
- PASS concurrent 40-second production export took 2,857,563 µs including local publication. Python wave verified 1,920,008 stereo PCM16 frames at 48 kHz. First pair (9830, -4915), release decays to zero over eight frames. Peak sampled process working set 18,583,552 bytes at approximately 25 ms intervals. Other verification was active. This small fixture cannot establish scale, OS jitter, actual underruns or audible quality.
- PASS independent MCP SDK client for the existing separately registered pulse instrument. NOT RUN retained or external MCP workflow, physical listening, long endurance, high-density replacements and native accessibility. BLOCKED external adapter admission on thread-affine lifecycle and shutdown. No executable in this record scans or hosts external instruments.

## Reproduce

Use an x64 MSVC developer environment for the desktop and a GCC shell for the second build. Use a fresh report directory. The opt-in device probe opens the default output with silent samples.

```powershell
$build = '.local/build/retained-ms'
cmake --preset desktop-release -B $build
cmake --build $build --parallel 5
ctest --test-dir $build --parallel 3 --output-on-failure --output-junit ms-final.xml
$probe = "$build/kj-provider-test-desktop_artefacts/Release/KJ Provider Verification.exe"
$report = Join-Path $PWD (".local/reports/retained-" + [guid]::NewGuid().ToString("N"))
& $probe --verify-retained $report | Out-Host
Get-Content "$report/processor.txt"
$env:PYTHONPATH = "$PWD/services/mcp"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/provider_workflow.py --desktop $probe --reports "$report/provider"
cmake --preset release -B .local/build/retained-gcc -DCMAKE_CXX_COMPILER=c++
cmake --build .local/build/retained-gcc --parallel 2
ctest --test-dir .local/build/retained-gcc --parallel 3 --output-on-failure --output-junit gcc-final.xml
```

Local evidence is under `.local/reports/retained-ba0e829a71204d039d0cf9608f214a66` and the two build trees. The normal desktop keeps the [native production workflow](../engineering/channel-rack.md#desktop-walkthrough). The fixture exists only in verification binaries.
