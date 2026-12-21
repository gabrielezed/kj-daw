# PLUGIN-002 | Windows transport measurements and fault tests

[ADR-049](../decisions/0049-vst3-process-isolation.md) is proposed. The Windows desktop isolates retained effect admission, processing and offline instances. Instruments and original editors still run in KJ. A verification executable exercises the production catalog as well as a separate measurement composition.

## Production effect checkpoint

Source `b77cefbf0ca27e45b6c34d5d6c4710d303e5df34`, Windows x64 Release, MSVC 19.44, JUCE 8.0.13. The local CMake and CTest commands are under [Reproduce](#reproduce). The baseline experiment below predates protocol v2.

| Check | Result | Scope |
| --- | --- | --- |
| `cmake --build --preset desktop-release --parallel 5` and `ctest --preset desktop-release -L vst3` | PASS | Six tests including ABI admission, editor attachment, effect workflow, determinism and both isolation probes. |
| `vst3-isolation-faults` live graph | PASS | Two audible tracks with the default desktop providers. After two blocks, crash the effect with exit 71 or stall it indefinitely. Check subsequent stereo samples against the dry sibling alone, unchanged timing, revision and undo/redo entries. Save unsaved edits, reload the project and apply `BypassInsert`. The checkpoint survives and no effect lane starts. |
| `vst3-isolation-faults` state and capacity | PASS | Activate, queue clear, deliver 0.25 gain, capture, restore on a reference processor and compare output. Hold all eight reservations, require a limit error and construct again after releasing one. This tests the admission gate without allocating 6 GiB. |
| `vst3-isolation-faults` export | PASS | Full stereo PCM16 WAV, 48 kHz, 256-frame blocks, same instrument and local versus isolated effect. Both 192,044 bytes with SHA-256 `7ca756d928c87064203a3fd2a6deb3ddef616f566c260486c03d81c3b69b906a`. Crash or five-second watchdog aborts with an I/O error and no destination file. |
| `isolation-protocol` and `unit` | PASS | One outage for exit or hang, three missed callbacks to latch hung. No extra waits for splits or false hang downstream. Trace identical deadlines across delay arrival, tempo and meter boundaries. |
| `ctest --preset desktop-release -LE vst3` | PASS | Remaining 21 desktop, live, architecture, core, headless and persistence suites. |
| `go test -count=1 ./...` in `services/mcp-worker` and `python -m unittest discover -s tests/mcp` | PASS | Existing worker and Python tests. |
| `tools/test-mcp.ps1` | PASS | Existing SDK workflows, including live, transport and VST3. |
| `pwsh -File tools/generate-agent-state.ps1 -Headless .local/build/desktop-msvc/bin/kj-headless.exe` and `pwsh -File tools/check-docs.ps1` | PASS | Generated inventories unchanged. |
| [Linux Release](https://github.com/gabrielezed/kj-daw/actions/runs/50835215217/job/156892610252) | PASS | All 13 tests including `isolation-callback-dependencies`. The audit covers the portable consumer with opaque IPC hooks. |
| [Worker](https://github.com/gabrielezed/kj-daw/actions/runs/50835215217/job/156892609604) | PASS | `go vet ./...`, `go test ./...`, `go test -race ./...` and cross-builds. |
| [Linux ASan/UBSan](https://github.com/gabrielezed/kj-daw/actions/runs/50835215217/job/156892610246) | PASS | All 12 tests including portable isolation under both sanitizers. |
| [MSVC Debug](https://github.com/gabrielezed/kj-daw/actions/runs/50835215217/job/156892610132) | PASS | `ctest --test-dir .local/build/msvc-debug -C Debug --output-on-failure` passed all 27 tests including desktop and live. MCP workflows passed. |
| [Windows package](https://github.com/gabrielezed/kj-daw/actions/runs/50835215217/job/156892610187) | PASS | `cmake --build .local/build/package --config Release --target kj-desktop` with `BUILD_TESTING=OFF`. |
| Real desktop fault, runtime Restart, MCP observation and recovery | NOT RUN | The graph harness drives `mix_stereo` directly. The explicit restart check uses the probe link. Public health, safe workspace recovery and restart are pending. |
| Concurrent full-chain pressure, hardware deadlines, owner listening, commercial devices, remote editors and job-specific fault injection | NOT RUN | Per-process limits and one fixture do not establish end-to-end capacity or compatibility. |

FAIL during development before `b77cefb`. The first deadline test supplied an invalid scalar to a processor insert. Passing the required zero fixed setup and allowed the split assertions to run.

[Protocol v2 on Windows CI](https://github.com/gabrielezed/kj-daw/actions/runs/50835215217/job/156892610132), same 512-block experiment as below, in µs. Every synchronous row met the full period. The instrument pipeline missed at 64 and 256 frames. Synchronous FX startup was 3.27–3.42 s on this runner. Run-to-run scheduling and load are uncontrolled.

| Fixture | Frames | Sync round trip p50 / p99 / max | Pipeline service p50 / p99 / max | Pipeline parent p99 | Misses sync / pipeline |
| --- | ---: | ---: | ---: | ---: | ---: |
| Effect | 64 | 66.6 / 293.5 / 892.6 | 48.5 / 109.3 / 293.6 | 24.9 | 0 / 0 |
| Effect | 128 | 78.2 / 187.2 / 442.9 | 61.0 / 141.0 / 278.2 | 32.6 | 0 / 0 |
| Effect | 256 | 111.4 / 245.7 / 489.0 | 80.4 / 185.1 / 334.4 | 50.5 | 0 / 0 |
| Instrument | 64 | 85.5 / 291.5 / 1103.0 | 73.8 / 399.9 / 1362.9 | 25.6 | 0 / 1 |
| Instrument | 128 | 117.3 / 408.7 / 1107.3 | 92.8 / 269.5 / 1548.6 | 31.6 | 0 / 0 |
| Instrument | 256 | 157.5 / 316.2 / 450.3 | 121.8 / 636.8 / 5735.6 | 61.0 | 0 / 1 |

Local `vst3-isolation-probe` sync round-trip p99 at 64 / 128 / 256 frames was 24.7 / 17.9 / 58.7 µs for FX and 46.5 / 28.9 / 64.8 µs for instruments. Pipeline service p99 was 29.8 / 37.6 / 28.7 and 32.2 / 39.3 / 46.3 µs respectively. Zero misses with one whole period per probe. These figures exclude the production shared-deadline policy.

Local SHA-256 for `KJ.exe` was `b62652f0e390dee916ae1e96f46529c30616a4765a7418a03f9684046dc70300`, effect module `b66c41218a2fc5861849f7ee6f7f42a84ad00437f1d3f98914417098578dd524` and instrument module `1356a60d483b3b9db5a762bbc3b7b25ede3a7c7bf5bab553a1ecf65006a9c0ca`.

## Timing experiment

PASS [Windows CI](https://github.com/gabrielezed/kj-daw/actions/runs/50825689916/job/156859529026), clean `e9778f0121cb058376dd7d13f0d7acba3b5571b7`. Windows Server 2022 x64, MSVC 14.44.35207 Debug, Ninja Multi-Config, CMake 3.31.6, JUCE 8.0.13. The `verification-msvc-debug` artifact contains `isolation.tsv`, SHA-256 `cd55a8c838893041cb6c279b3214a546d159ccbb27f5924b52dab3d43d34e9b6`.

The [probe](../../tests/vst3/isolation_probe.cpp) launches one fresh child per fixture, block length and remote mode. One parent reference runs the same inputs. Each row uses 512 blocks at 48 kHz, maximum setup block 256, one note pair per instrument block or varying stereo input for the gain effect. The in-process baseline runs back-to-back. The live IPC loops busy-pace starts one period apart using QueryPerformanceCounter. The child sleeps on events. No hardware callback, concurrent chain or scheduling priority changes. Offline uses a five-second timeout without pacing. Every returned channel must match the reference float bytes, including late replies drained for measurement. The test checks for audible output.

Times are p50 / p99 / maximum in microseconds. Sync spans submission through validated output. Pipeline service spans submission through the child writing the previous block's completion timestamp, immediately before signaling. The parent reads it one period later. Pipeline parent time covers current submission and previous collection including the parity check. It excludes the final drain. A miss means the sync round trip took at least one period, or the pipeline reply was unavailable at consumption or completed at or after one period. Late measurement drains can inflate parent times. The probe does not fail CI on a jitter count.

| Fixture | Frames | Period µs | In process | Sync round trip | Pipeline service | Pipeline parent | Misses local / sync / pipeline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Effect | 64 | 1,333.3 | 10.1 / 12.7 / 58.1 | 42.3 / 112.6 / 1315.5 | 37.9 / 102.6 / 293.1 | 13.3 / 24 / 33.4 | 0 / 0 / 0 |
| Effect | 128 | 2,666.7 | 12.9 / 26.6 / 55.2 | 54.7 / 105 / 260.9 | 44.2 / 95.7 / 278.7 | 17.2 / 21.4 / 27 | 0 / 0 / 0 |
| Effect | 256 | 5,333.3 | 20.3 / 35.7 / 62.2 | 77.3 / 163.3 / 353.6 | 59.9 / 127.3 / 675.4 | 26 / 37.5 / 52.8 | 0 / 0 / 0 |
| Instrument | 64 | 1,333.3 | 26.7 / 34.8 / 172.7 | 61.2 / 115.9 / 260.9 | 56.6 / 87.5 / 309 | 13 / 16.2 / 22.6 | 0 / 0 / 0 |
| Instrument | 128 | 2,666.7 | 32.8 / 54.1 / 127.4 | 80.2 / 142.2 / 307.9 | 68.3 / 136.1 / 171.8 | 18.3 / 25 / 29.1 | 0 / 0 / 0 |
| Instrument | 256 | 5,333.3 | 46.8 / 66.2 / 148 | 107.9 / 206.4 / 978.5 | 88.1 / 172.2 / 322.3 | 26.7 / 42.6 / 64.6 | 0 / 0 / 0 |

At 64 frames the maximum sync effect left 17.8 µs for all other work. Zero measured misses cannot establish safe serial capacity. One child used 5,521,408–5,672,960 private bytes for the effect, 29,949,952–30,466,048 for the instrument, sampled after activation. Startup including process creation, fingerprint checks, enumeration, admission, restore, activation and the memory sample took 1,981–2,084 ms and 2,348–2,411 ms respectively. The initial local Release probe on the same measurement sources took 211–248 ms and 248–292 ms. Neither is a cold disk benchmark.

## Initial probe evidence

PASS local Windows x64 Release at `5b71dfcc260e7ec846885f07a922766c9ba9dc68`, MSVC 19.44.35230, CMake 4.4.4, Ninja, JUCE 8.0.13. All six VST3 tests and the remaining 21 CTests including live passed. Local sync p99 at 64 / 128 / 256 frames was 21.9 / 13.3 / 25.9 µs for the effect and 26.5 / 28.2 / 33.0 µs for the instrument. No live deadline miss in this run.

- `vst3-isolation-faults` restores controlled effect presets. The disposable child exits in processing (71), restore (74) or editor creation (75), hangs indefinitely or sleeps 100 ms once. Check silent failed blocks, hung after three misses, late recovery, explicit restart with committed gain and fault count retention. Exit uses TerminateProcess to avoid interactive crash dialogs.
- A session with unsaved edits stays open alongside the fault probes. Its revision and undo/redo entries survive. Saving and reopening preserve the project. Compare the complete non-silent stereo PCM16 vector of the instrument feeding the insert through `render_production_signal` at 48 kHz with the local and test-only isolated catalogs. The fault probes drive the link directly, outside the live transport.
- `isolation-protocol` exercises framing, context, events, malformed responses, timing changes, NaN and infinity substitution, clamps, stale slots, timeouts, counter retention and explicit restart with a fake child. [Linux ASan/UBSan](https://github.com/gabrielezed/kj-daw/actions/runs/50827601244) passed at this revision.
- FAIL during development. JUCE rounded the fault selector, corrected by using hundredths. The Linux Release dependency audit detected a compiler popcount helper. `2cd7abc` uses a direct power-of-two check. The audit inspects optimized portable consumer relocations with opaque send/read hooks. It cannot certify Win32 scheduling or memory behavior inside a driver.

Local SHA-256 at `5b71dfc`

| Artifact | SHA-256 |
| --- | --- |
| Verification KJ.exe | `6230e503b6b4a5f7a43184e8ea0abe22b8dee1bb3b376507141c378248ad731b` |
| Instrument x64 module | `1356a60d483b3b9db5a762bbc3b7b25ede3a7c7bf5bab553a1ecf65006a9c0ca` |
| Effect x64 module | `ace8111b3bbd38dcea7ca7bec28703612aa276b55bc4fc6f209259b4186b2e52` |

## Reproduce

Use the [MSVC environment](../agents/environment.md). The local build reused the pinned JUCE and Catch2 sources via FetchContent overrides. CI uses the normal [workflow](../../.github/workflows/ci.yml) and copies the TSV to the Windows verification artifact.

```powershell
./tools/ci-enter-msvc.ps1
cmake --preset desktop-release
cmake --build --preset desktop-release --parallel 5
ctest --preset desktop-release -L vst3
ctest --preset desktop-release -LE vst3
Get-Content .local/build/desktop-msvc/isolation.tsv
Get-Content .local/build/desktop-msvc/isolation-faults.txt
Push-Location services/mcp-worker
go test -count=1 ./...
go build -o ../../.local/kj-mcp.exe ./cmd/kj-mcp
Pop-Location
python -m unittest discover -s tests/mcp
$build = '.local/build/desktop-msvc'
New-Item -ItemType Directory -Force "$build/bin/Release"
Copy-Item "$build/bin/kj-headless.exe" "$build/bin/Release/kj-headless.exe"
./tools/test-mcp.ps1 -Build $build -Configuration Release -Reports .local/reports/mcp-final -Server .local/kj-mcp.exe
```

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan && ctest --preset asan-ubsan
```
