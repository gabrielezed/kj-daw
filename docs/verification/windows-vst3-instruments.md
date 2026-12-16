# Windows VST3 verification

## Interactive technical gate, 15 December 2026

**PLUGIN-001 VERIFY** for admitted cooperative Windows x64 stereo instruments. [Draft PR #11](https://github.com/gabrielezed/kj-daw/pull/11) retains the [processor lifecycle](windows-processor-lifecycle.md). [ADR-023](../decisions/0023-vst3-instrument-admission.md) records the configuration contract and [musician workflow](../engineering/vst3-instruments.md) describes the boundaries. The previous checkpoint below is historical.

Clean source `e811f2a2572f8d185d915bc60f92c69564125a90`, including implementation `7962b82101c9856b1a02b746979b6fb15617db27`. Windows x64, CMake 4.4.4, Ninja, JUCE 8.0.13, MSVC 19.44 Release and WinLibs GCC 16.2.0 Release. Project 7, API 1. Run the application from `.local/build/closure-prod/kj-desktop_artefacts/Release/KJ.exe`. Its generated identity says clean, BUILD_TESTING is OFF and the authorized scanner child exited successfully. No test provider registration in production.

| Local artifact | SHA-256 |
| --- | --- |
| Production desktop | `438a8e06d9bdf0abc1cf68695278e31f46254adea6c2a3f18a03486a89d775e0` |
| Verification desktop under closure-ms | `5d8e10eb117707b988bc2e3201581373173129ce93f0bfb995fb72604e98c131` |
| ABI fixture x86_64-win binary | `2a6fef579e02bc9174ec77eacc018e157c93aaf7a551b7b807eb1c97e72eae55` |
| MSVC verification headless | `3f22df90d81f5306ead189c30ce2711719c5758de59ef6c0bc8d03858d342261` |
| GCC headless | `a13249a9e47aa968f928d7d1bee3dd4cf58cec1d0802ba5c5789213efdee2ac5` |
| 132-second ABI WAV | `ba339c85df2ca1d5129ea51464334871e8810a54d6a44778dbd66dc80deaeb6b` |
| Independent default FabFilter One export | `41f3fa4c74933bb54b97c0b010d2dbdf104d0ea47979cda53c332f16be0035d2` |

### PASS on the clean source

- MSVC 20/20 and GCC 11/11 CTest groups. Includes source boundaries, provider-free link, retained ownership, storage faults, long export, UI and live protocol. All seven MSVC native WAVs matched the retained affine-final SHA-256 values. Seven adapter unit tests, both conformance profiles and independent SDK workflows for VST3, provider, retained, live, transport, pattern, timing, production, assets, Channel Rack and render analysis passed. [PR CI](https://github.com/gabrielezed/kj-daw/actions/runs/49499039994) and [branch CI](https://github.com/gabrielezed/kj-daw/actions/runs/49499028778) cover Ubuntu Release, ASan/UBSan and Windows MSVC Debug.
- The [fixture editor](../../tests/vst3/fixture.cpp) was driven through its attached native peer. At a 0.2 baseline the playing meter crossed 0.74 and 0.89 before release. No intermediate writes. Release produced one undoable revision, a restored 0.899991 left peak and no new playing schedule. The adapter compares independent preset replay and editor configuration. It never captures evolving voices on the callback. A cached reference component is created lazily. Schedule counts bound live instance reconstruction because each new retained schedule owns new leases.
- [Workspace](../../tests/desktop/WorkspaceVerification.cpp) and [ABI](../../tests/vst3/verification.cpp) exercises included return to baseline, oversized capture after preview, refusal and discard, removal, replacement, stale session callbacks, project replacement, same-slot and history conflicts, mixer publication, MIDI insertion, stop, seek, pattern loop and device restart. Silent trim during a bracketed gesture forced replacement. Multi-control, metadata and latency changes could not authorize reuse. Also passed silent preset detection, indirect preset restoration, malformed state, missing-provider preservation, excessive inventories, oversized admission, mono rejection and scanner crash, timeout, cancellation and malformed response.
- [MCP workflow](../../services/mcp/tests/vst3_workflow.py) rendered a candidate at 0.400006 and committed audio at 0.199988 while the editor and arrangement were active. The original slot and editor were unchanged. A pending gesture blocked remote rendering and conflicting writes. A mixer change remained available. Save to a new path folded overrides into the preset and restored 0.749992. Undo, redo, API restoration, mixed export and cooperative close with open editor and concurrent offline export passed. On a disposable copy of saved.kj the storage-fault helper interrupted pattern-save at ready. Recovery reported saved and candidate, and publishing reproduced the exact file except for the expected phrase rename.
- Production GUI selector, shared catalog and SDK returned 2,048 descriptors and a 254,169-byte state. The selector generated no false current values. Eight API batches added 511 overrides alongside Level. Override 513 failed atomically. Exact 256 KiB and 512-entry format round trip passed. Three additional dynamic registrations with 500 fields each and fully escaped 160-byte labels and units returned 1,144,386 compact SDK bytes. The separate 3 x 512-field shared discovery test serialized 1,189,958 bytes and rejected a fourth registration. A local size-only wrapper around WindowsPipe.exchange observed maximum response bodies of 1,199,808 bytes for the multiple-registration session and 362,412 for VST3, below 2,097,152. These are measurements of the tested catalogs. The [aggregate admission charges](../engineering/device-providers.md) bound other inventories.
- Authorized FabFilter One 3.5.2.0, same class and digest as below. Original editor attached twice. Default project reopen and 269,000-frame stereo export reached PCM16 peaks 6806/6806. In a separate playback run, Windows automation dragged Cutoff Frequency and Attack, selected Pink Noise then Sawtooth via the original preset arrows, dragged Volume and used Apply. Revisions advanced 4 to 9, schedules 1 to 4. Attack and Volume retained their schedules. The preset switches and first drag used replacement. Final meter about 0.08527, saved state equal on reopen, independent excerpt peak 2797. No physical input or owner listening implied.

### Endpoint and limits

Silent verification on Altoparlanti (3- USB Sound Device), 48 kHz, 480 samples. Trigger-to-meter includes the fixture timer, desktop service and audio observation. Kernel statistics exclude device scheduling jitter, physical underruns and output latency.

| Scenario | Blocks | Kernel p50 / p99 / max, microseconds | Other observations |
| --- | ---: | --- | --- |
| ABI and native tracks | 500 | 31 / 46 / 300 | 43 ms trigger to meter. 40 repeated releases with advancing playback, zero live reconstructions. Max editor service including checkpoint 1,823 us in this warmed loop. Max owner-domain call 20,170 us, peak retiring 2, shutdown 62 ms. |
| FabFilter One | 3,047 | 30 / 57 / 272 | Owner-domain max 11,452 us, peak retiring 2. |
| Dense retained lifecycle | 3,201 | 17 / 25 / 133 | 156 rounds, 639 acquisitions and destructions, zero invalid calls, peak retiring 4, max retirement 38,918 us. |

No measured kernel exceeded its nominal deadline. Replacing a schedule can interrupt voices. RT-001 remains PARTIAL. No universal vendor, timing or continuity guarantee follows.

**FAIL during development, corrected.** JUCE filtered a metadata test with no actual rename. The fixture now changes a real title. The shutdown harness initially failed to dispatch asynchronous export completion. It now pumps messages. GCC and Linux rejected a missing clips initializer on 7962b82, corrected in e811f2a. The [previous interactive CI](https://github.com/gabrielezed/kj-daw/actions/runs/49492450488) passed independently.

**NOT RUN.** Owner approval and listening, physical input, cross-endpoint endurance, scheduling jitter, physical underrun counts, exhaustive concurrent vendor callback interleavings and broader plugin coverage. Notification overlap protection was reviewed against the writer count, batch eligibility and serial checks. The controlled UI exercises ordered notifications and conflict paths.

**BLOCKED.** Safe recovery from a non-returning in-process vendor call requires isolation beyond the cooperative lifecycle. The external watchdog verified detection on a disposable process. Dynamic changes to active buses or latency without reliable notification remain unsupported.

### Reproduce this checkpoint

Use the [local toolchains](../agents/environment.md) and the commands below from the repository root in the appropriate shells. Both MSVC configurations used the cached JUCE source and the test builds used cached Catch2 under .local/build/desktop-msvc/_deps. Run the independent service scripts in the pinned virtual environment.

```powershell
cmake --preset desktop-release -B .local/build/closure-ms -DCMAKE_CXX_COMPILER=cl
cmake --preset desktop-release -B .local/build/closure-prod -DCMAKE_CXX_COMPILER=cl -DBUILD_TESTING=OFF
cmake --preset release -B .local/build/closure-gcc -DCMAKE_CXX_COMPILER=c++
foreach ($build in 'closure-ms','closure-prod','closure-gcc') {
    cmake --build ".local/build/$build" --parallel 4
    if ($build -ne 'closure-prod') { ctest --test-dir ".local/build/$build" --parallel 3 --output-on-failure --output-junit e811.xml }
}
$d = ".local/build/closure-ms"
$exe = "$d/kj-desktop_artefacts/Release/KJ.exe"
$fixture = "$d/kj-vst3-abi-fixture_artefacts/Release/VST3/KJ ABI Instrument.vst3"
$provider = "$d/kj-provider-test-desktop_artefacts/Release/KJ Provider Verification.exe"
$out = ".local/reports/closure/e811"
$env:PYTHONPATH = "$PWD/services/mcp"
python services/mcp/tests/vst3_workflow.py --desktop $exe --fixture $fixture --reports "$out/vst3"
python services/mcp/tests/provider_workflow.py --desktop $provider --reports "$out/provider"
python services/mcp/tests/retained_workflow.py --desktop $provider --reports "$out/retained"
python tests/providers/watchdog.py $provider "$out/lifecycle" workspace-close owner-close hang lifecycle idle-close failed-close queued-close retire-close dense
```

For the authorized local binary use --verify-external-vst3 BUNDLE DIRECTORY and --verify-vst3-interaction DIRECTORY with bundle-path.txt in a fresh directory. Interact with the original window and close it. Preserve .local/reports/closure/vendor-e811, external-e811, golden and e811, .local/closure-workflows-e811.log and the build-local XML. The verification desktop used --verify-vst3-live for the SDK run. The same application paths are exercised in silent mode. The production executable omits test entry points.

## Historical implementation checkpoint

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

### Historical controlled fixture and client measurements

The [fixture source](../../tests/vst3/fixture.cpp) declares class `abcdef019182faeb4b6a547341624931`, version 0.1.0, two editable parameters including the host-visible bypass, no input, stereo output and zero latency and tail at 48 kHz with maximum block 256. Its canonical state is 12,512 bytes. Fault variants are disposable binary copies whose filenames activate crash, hang or malformed output paths only in the verification fixture. Cancel and timeout close the Job Object. The editor slider test uses a fixture-only Win32 window property and the slider's real parameter listener; it does not certify physical mouse or keyboard interaction. The MCP client observed plan and project revision 5, candidate peaks 0.400006 and 0.199982, committed peaks 0.199988 and 0.100006, and undo at revision 7. Saving an editor change of 0.75 advanced the revision and persisted that state. It used the real Windows audio callback in silent verification mode. Physical underruns, multi-endpoint endurance and hardware listening remain NOT RUN.

Development failures included rejection of the 2,000-plus JUCE MIDI mapping placeholders before filtering the automatable parameter inventory, the original infinite-tail rejection, and native input synthesis failing to reach the embedded fixture slider. The automated test drives the attached fixture slider on its peer instead. Native WAV parity used Evening Study for format 1. A preliminary check mistakenly compared a different format 1 project, Evening Desktop. Using the recorded fixture reproduced all seven hashes unchanged.

### Historical independent vendor results

The owner authorized local execution of the installed FabFilter One. No additional third-party binary was downloaded, installed or executed. VST3 class `9240fc4010cd45a0b7dacecaddc2e97a`, SHA-256 `42ff5f0770380a9dc9260c9a6117ef3bb74a0c9ad610843ee9042e51c8ef8359`. Zero inputs, two outputs, 48,000 Hz, 256 maximum frames, 33 exposed automatable parameters, 337 canonical preset bytes, zero reported latency. Development FAIL with the original unbounded-tail rejection. The vendor reports an infinite tail. The adapter cutoff yielded 240,000 tail frames and a 269,000-frame stereo export with peak absolute PCM16 values 6808 on both channels on the clean run (6801 in a prior run) from the reopened project. Independent output was generated by the installed instrument through KJ's production path.

### Historical reproduction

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
