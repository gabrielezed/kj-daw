# Windows production export verification

Baseline is the content of PATTERN-002 integrated in [PR #9](https://github.com/gabrielezed/kj-daw/pull/9) at `78ca1eab2a3154c0f15a13a384974bf8400bc9bb`. The previous executable comes from `66c8cc9d5c428000791f09ffbfc1f8f6550b9399`. [PATTERN-002 hashes](windows-channel-rack.md)

The [EXPORT-001 draft](https://github.com/gabrielezed/kj-daw/pull/10) candidate was built from clean source `25efc45213e14e87025891d52c72e4bf9f9b3ab4`. Its version is KJ 0.1.0-alpha.6, project format 7, operation API 1. Windows x64 build 26200 used CMake 4.4.4, Ninja, MSVC 19.44.35230 Release and JUCE 8.0.13. Headless also passed under GCC 16.2.0 Release. Local JUnit results, build manifests, native capture, device evidence and WAV files are in `.local/reports/long-form-export/final`.

| Artifact | SHA-256 |
| --- | --- |
| MSVC Release KJ.exe | `db4efea4b9cb5b85fff0d83a449317a9da5869fc4bfde855cc784c4d3d05bfa9` |
| MSVC Release kj-headless.exe | `4cd7f346d4a8ef7588c99080b4f8f4fe1cbb76e00eb02da510b37c8834538de2` |
| MSVC Release kj-export-probe.exe | `24d3174ce26ad061a672788648515188f6ce5b5fa7f1da76456205f058a3ab3a` |
| GCC Release kj-headless.exe | `724646f56e036d5e2c2be877e3d8a67d350a6cbb457f44d02724e4ef27ffa110` |
| Dense project | `050cf145f85a3a77a473e580d0395ec90b878d19aa2b70c0d7baa9a4a2c2298b` |
| Sparse project | `3645b4c8f1607e201bc9f5b46f9fcf04296d92d3144434637d150c717cab1a95` |
| Dense WAV, both desktop and CLI | `23baf9e0bdc4ea83e6a9c84c2d0b4b08fa1b3c4bff3ae81fe592ce4c1f5072fa` |
| Sparse WAV | `2143cadf6e88cae6abda827e835f5f1d71e0660768097a4c25ebf86db1ff1189` |

| Gate | Result | Observation |
| --- | --- | --- |
| Windows suites and ARCH-001 | PASS | MSVC Release 18/18 and GCC Release 11/11 CTest groups. Provider-free core, extension/dependency enforcement, third-provider extensibility/editor and generic asset binding passed. |
| Linux CI | PASS | Ubuntu 24.04 Release and ASan/UBSan on the tested source. The POSIX integration also induced a real staged write failure with a process file-size limit. [Candidate CI](https://github.com/gabrielezed/kj-daw/actions/runs/49089584176) |
| Short compatibility and migration | PASS | Formats 1–7 reproduced byte-for-byte WAVs against the verified PATTERN-002 MSVC executable. Mono formats 1–3 include Lantern Crossing. Stereo formats 4–7 include Copper Coast, After Hours and Yard Signal. Retained and streamed PCM also matched across block and write sizes. Unit checks covered pan, mute/solo, master, pre-clamp and post-clamp counts. |
| Retained feedback and independent clients | PASS | Direct Windows IPC and independent MCP stdio kept revision/candidate provenance, measurements, cancellation, revocation and workspace invariants. Separate SDK workflows also passed Channel Rack and third-provider checks. |
| Long playback and publication | PASS | Dense and sparse fixtures met their exact frame oracle, header, channel and PCM16 checks in Python and ffprobe 9.0.2. Long excerpts matched their slice of the full file across a tempo boundary and final one-shot/release material. The wide-index fixture played and exported with 66,560 sounding occurrences. |
| Publication failures and interruption | PASS | Explicit overwrite, late collision, managed paths, project signatures, hard-link aliases, free-space preflight, stream failure, short write, RIFF limit and a Windows target held without delete sharing. Forced process termination left the prior WAV and an inert stage. A subsequent export succeeded. |
| Cancellation and native input | PASS | Preparing, rendering and finalizing cancellation preserve the prior output. Native Win32 click through the JUCE peer at 96 DPI after visible frame progress stopped the worker in 3.60 ms. A Windows console Ctrl+Break during an active CLI overwrite exited with status 130 after 17.93 ms and preserved the prior WAV. |
| Hardware overlap | PASS | One USB output at 48 kHz, stereo, 480 frames, nominal 10 ms block deadline. During long playback and export the harness exercised a note edit, gain & pan edits, seek, pattern looping and arrangement resume. The callback kernel measured 239 blocks, median 28 µs, p99 65 µs and max 68 µs. Zero measured blocks exceeded the nominal deadline. Desktop export matched the same initial CLI snapshot. |
| Owner workflow, broader device and durability evidence | NOT RUN | Native picker and overwrite acceptance, listening, keyboard-only and screen-reader use, native multi-DPI, device endurance/underruns, OS crash, physical power loss and configured Codex host consent remain separate checks. |

### Long-form measurements

The CLI wall times include process startup, asset loading, preparation, rendering and file publication. Peak and median working-set measurements are for the whole headless process, sampled every approximately 10 ms. Scheduled bytes are resident schedule capacity during rendering. They exclude temporary expansion and sort storage. Shared asset bytes are separate from the schedule and output buffer.

| Fixture | Seconds / frames | Sounding occurrences / occurrence-frames | Wall / audio seconds per wall second | Peak / median staging working set | Resident schedule / staged output |
| --- | --- | --- | --- | --- | --- |
| Dense | 889.739729 / 42,707,507 | 9,205 / 97,198,963 | 3.69 s / 241× | 10,371,072 / 8,413,184 bytes | 1,815,872 / 170,830,072 bytes |
| Sparse | 1,799.786292 / 86,389,742 | 284 / 3,001,922 | 3.74 s / 481× | 6,897,664 / 6,889,472 bytes | 48,704 / 345,559,012 bytes |

Both use 55,200 decoded asset bytes and 27,732 encoded asset bytes shared with the source, 65,536 bytes of WAV buffering and 135,168 bytes of block-processing scratch. The larger file illustrates duration-independent PCM buffering. The dense schedule uses more memory because it retains more prepared occurrences. Callback measurements cover kernel execution, with OS scheduling jitter, hardware latency, underruns and listening outside the run.

## Reproduce

The [local export contract](../engineering/production-export.md) describes the native and CLI routes. The Python harness generates dense and sparse disposable projects from Yard Signal. It measures process working set and uses Python's WAV reader, an exact rational frame oracle and ffprobe when available. It compares retained and streaming bytes at 256- and 97-frame block sizes and 64 KiB and 4,094-byte write thresholds. It also checks excerpts, destination conflicts, insufficient-space prediction, bad and incomplete writes, process termination and cancellation. The native harness uses a dedicated Windows desktop, and the optional device probe uses silent output on the default endpoint.

```powershell
cmake --preset desktop-release -B .local/build/long-form-desktop
cmake --build .local/build/long-form-desktop --parallel 6
ctest --test-dir .local/build/long-form-desktop --output-on-failure --parallel 3
cmake --preset release -B .local/build/long-form-release -DCMAKE_CXX_COMPILER=c++
cmake --build .local/build/long-form-release --parallel 5
ctest --test-dir .local/build/long-form-release --output-on-failure --parallel 3
$build = '.local/build/long-form-desktop'
$desktop = "$build/kj-desktop_artefacts/Release/KJ.exe"
$headless = "$build/bin/kj-headless.exe"
$report = '.local/reports/long-form-export/repeat'
python tests/integration/long_form_export.py $headless "$build/bin/kj-export-probe.exe" tests/fixtures "$report/media"
./tools/test-native-midi.ps1 -Executable $desktop -ReportDirectory "$report/native"
& $desktop --verify-long-export-device "$report/media/production.kj" "$report/device"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/render_analysis_workflow.py --desktop $desktop --headless $headless --reports "$report/mcp"
./tools/build-evidence.ps1 -Configuration 'MSVC Release' -Artifact @($desktop, $headless) -Output "$report/build.json"
./tools/check-docs.ps1
```

Owner listening, native picker and overwrite acceptance, multi-DPI and screen-reader testing, endurance, OS crash and physical durability remain open. [Owner acceptance inventory](owner-acceptance.md)
