# Windows VST3 verification

This record covers the first PLUGIN-001 implementation on the existing [draft PR #11](https://github.com/gabrielezed/kj-daw/pull/11). The earlier [RT-001 record](windows-processor-lifecycle.md) preserves the generic retained-processor evidence. See [adapter contract and musician workflow](../engineering/vst3-instruments.md).

Tested source `3dca77b2e69e2e0650ceba0f2cb2f9a003eec1bc` (clean) carries implementation `23e5580719ad30e50bceea8b1b31b828227e77a0`. Windows x64 build 26200, CMake 4.4.4 and Ninja, MSVC 19.44.35230 Release, GCC 16.2.0 Release, JUCE 8.0.13. The local JUCE archive hash was `6aedfcaf2474f6a1d841081f12a21e03035e4c39da5805d0c2b51d05da1373b7`. KJ 0.1.0-alpha.6, project 7, API 1.

| Artifact | SHA-256 |
| --- | --- |
| MSVC Release desktop, verification enabled | `343f8db32c9bd3365ca9b46b53f8a089e209778bfd9e9079365b01146bafeced` |
| MSVC Release desktop, BUILD_TESTING=OFF | `ca91038ae0c7fdb13504fb51661cafa5e26c6bda20c6534609fa11b6b1b47ab6` |
| MSVC Release headless, test configuration | `731f9304962ec60b4aca817f98700e942a98f7465f5a5eed71dddb23804826e8` |
| GCC Release headless | `3d17fccf7e5b8f18dd81e6679125b51ed382db6c1fe9c20b385f7667eb1bf5bc` |
| Controlled VST3 x64 module | `517aacecd9061ee82d968195e93ad30086be541b8573c4546985f6839bf2e38e` |
| Controlled stereo export, 132 s | `ba339c85df2ca1d5129ea51464334871e8810a54d6a44778dbd66dc80deaeb6b` |
| Independent FabFilter One stereo export | `07ef300bfd450df6e4496830000b9483365ea941af803bdb0688145444723cc6` |

For normal launch use `.local/build/plugin-production-ms/kj-desktop_artefacts/Release/KJ.exe`. This build passed identity and authorized scanner smoke checks, with no test plugin target. The full local test matrix used `.local/build/plugin-ms/kj-desktop_artefacts/Release/KJ.exe`. Keep both builds and earlier RT-001 artifacts.

| Gate | Result and scope |
| --- | --- |
| A. Actual VST3 ABI | PASS. Independent test plugin built with JUCE VST3 client, no linkage to KJ device, audio or fixture providers. Isolated discovery, rejected stale fingerprint, crash, timed-out child, malformed output, cancellation, re-scan, parameter metadata, stereo processing, native editor attachment and release, and actual PCM16. |
| B. Musician workflow | PARTIAL. Blank-track original editor and audition, the attached fixture editor slider under a controlled Win32 trigger, Channel Rack and Piano Roll for a two-instrument pattern, pattern preview, arrangement, mixer and state checkpoints. Pending native edits blocked remote render and commit until desktop Save captured the new level at the next revision. Physical mouse and keyboard interaction, third-party preset switches, multiple DPIs and listening remain open. |
| C. Rendering and programmatic workflow | PASS for tested scope. Independent MCP SDK client discovered the plugin, assigned it, changed its level, played a revision, rendered committed and candidate audio during playback with the editor open, compared stereo analysis, undid the edit and saved. Controlled streamed production WAV matched the PCM from an independent retained production render and wrote a 132-second, 6,336,000-frame stereo arrangement. Cancellation preserved an absent destination. |
| D. Failure and lifecycle | PARTIAL. Scanner failure isolation, invalid preset framing, stale fingerprint, cooperative close and unapproved state preservation covered. Unsupported layouts and broader vendor failures NOT RUN. Recovery from non-returning in-process calls BLOCKED by the cooperative lifecycle contract. |
| E. Native regressions | PASS in Windows local runs. MSVC Release 20/20 CTest groups. GCC Release 11/11. Source/link extension checks, provider-free build, retained owner shutdown and format 1–7 native WAV hashes match the [prior verification](windows-processor-lifecycle.md). |
| F. Independent instrument | PASS for the authorized FabFilter One 3.5.2.0 discovery, admission, repeated editor attachment, canonical project reopen and streamed 48 kHz stereo WAV. Manual musical listening, extended use and owner acceptance NOT RUN. |

## Controlled fixture and client measurements

The [fixture source](../../tests/vst3/fixture.cpp) declares class `abcdef019182faeb4b6a547341624931`, version 0.1.0, two editable parameters including the host-visible bypass, no input, stereo output and zero latency and tail at 48 kHz with maximum block 256. Its canonical state is 12,512 bytes. Fault variants are disposable binary copies whose filenames activate crash, hang or malformed output paths only in the verification fixture. Cancel and timeout close the Job Object. The editor slider test uses a fixture-only Win32 window property and the slider's real parameter listener; it does not certify physical mouse or keyboard interaction. The MCP client observed plan and project revision 5, candidate peaks 0.400006 and 0.199982, committed peaks 0.199988 and 0.100006, and undo at revision 7. Saving an editor change of 0.75 advanced the revision and persisted that state. It used the real Windows audio callback in silent verification mode. Physical underruns, multi-endpoint endurance and hardware listening remain NOT RUN.

Development failures included rejection of the 2,000-plus JUCE MIDI mapping placeholders before filtering the automatable parameter inventory, the original infinite-tail rejection, and native input synthesis failing to reach the embedded fixture slider. The automated test drives the attached fixture slider on its peer instead. Native WAV parity used Evening Study for format 1. A preliminary check mistakenly compared a different format 1 project, Evening Desktop. Using the recorded fixture reproduced all seven hashes unchanged.

## Independent vendor results

The owner authorized local execution of the installed FabFilter One. No additional third-party binary was downloaded, installed or executed. VST3 class `9240fc4010cd45a0b7dacecaddc2e97a`, SHA-256 `42ff5f0770380a9dc9260c9a6117ef3bb74a0c9ad610843ee9042e51c8ef8359`. Zero inputs, two outputs, 48,000 Hz, 256 maximum frames, 33 exposed automatable parameters, 337 canonical preset bytes, zero reported latency. Development FAIL with the original unbounded-tail rejection. The vendor reports an infinite tail. The adapter cutoff yielded 240,000 tail frames and a 269,000-frame stereo export with peak absolute PCM16 values 6808 on both channels on the clean run (6801 in a prior run) from the reopened project. Independent output was generated by the installed instrument through KJ's production path.

## Reproduction

Run in initialized local MSVC and GCC environments. The ABI fixture target exists only when BUILD_TESTING is enabled on Windows x64. It is never registered in the production catalog on launch.

```powershell
cmake --preset desktop-release -B .local/build/plugin-ms
cmake --build .local/build/plugin-ms --parallel 5
ctest --test-dir .local/build/plugin-ms --parallel 3 --output-on-failure --output-junit plugin-ms.xml
cmake --preset release -B .local/build/plugin-gcc -DCMAKE_CXX_COMPILER=c++
cmake --build .local/build/plugin-gcc --parallel 3
ctest --test-dir .local/build/plugin-gcc --parallel 3 --output-on-failure --output-junit plugin-gcc.xml
$exe = ".local/build/plugin-ms/kj-desktop_artefacts/Release/KJ.exe"
$fixture = ".local/build/plugin-ms/kj-vst3-abi-fixture_artefacts/Release/VST3/KJ ABI Instrument.vst3"
$env:PYTHONPATH = "$PWD/services/mcp"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/vst3_workflow.py --desktop $exe --fixture $fixture --reports .local/reports/vst3-mcp
```

Run the independent test on the verification desktop with the explicitly authorized installed binary via `--verify-external-vst3 BUNDLE REPORT_DIRECTORY`. The no-test build uses the same desktop preset with `-B .local/build/plugin-production-ms -DBUILD_TESTING=OFF`. For native WAV parity render each named format fixture in [project formats](../engineering/project-formats.md) with the MSVC headless binary. Use mono for 1–3 and `--stereo` for 4–7, then compare SHA-256 against the retained WAVs under `.local/reports/affine-final/golden`.

Local ABI output is under `.local/build/plugin-ms/vst3-verification`. The MCP adapter also passed seven unit tests, both protocol conformance profiles and the independent Release and Debug client integration. The Debug runtime required the initialized MSVC environment on this machine. Final build manifests, independent vendor output and MCP traces are under `.local/reports/vst3-clean`. CTest records are `plugin-ms-final.xml` and `plugin-gcc-final.xml` in the respective build directories. [Windows and Linux CI for the implementation source](https://github.com/gabrielezed/kj-daw/actions/runs/49248948493) passed. The [verification-source Windows build and CTest step](https://github.com/gabrielezed/kj-daw/actions/runs/49249886115/job/151516984441) passed, but the optional MCP integration job timed out waiting for the audition callback. Linux Release and ASan/UBSan passed. The follow-up harness checks endpoint availability before requiring hardware assertions and still runs editor, checkpoint and MCP rendering when no endpoint exists. Local Debug and Release device audition and playback passed. The CI retry is tracked separately.
