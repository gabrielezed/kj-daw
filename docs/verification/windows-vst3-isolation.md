# PLUGIN-002 | Windows transport measurements and fault tests

[ADR-049](../decisions/0049-vst3-process-isolation.md) is proposed. The Windows desktop isolates instrument and effect admission, playback and production rendering. Original editor and monitor instances run together in a separate process. A verification executable exercises the production catalog as well as a separate measurement composition.

## Editor windows

Run `ctest --preset desktop-release -R 'isolation-protocol|vst3-editor|production-desktop-workflow'` on Windows. The portable [protocol tests](../../tests/vst3/editor_protocol_tests.cpp) cover a late proposal, superseding restores, refusal, retry, further changes and malformed snapshots. The [window probe](../../tests/vst3/editor_probe.cpp) checks child identity, loaded modules in the parent, styles, vendor resize, minimize and restore, refusal and retry, process exit and reservation release. Its timing log is `editor-isolation.txt` under the build root.

[Workspace verification](../../tests/desktop/WorkspaceVerification.cpp) drives a 48 kHz, 512-frame synthetic endpoint. See `editor-workspace/Release/desktop-live.txt`. Arm one editor event at creation, idle, gesture, capture, effect monitor processing or close. Exercise both exit and indefinite stall. Check transport advancement, committed signal, both audio generations and fault counts, revision, undo and redo availability, tap and preview cleanup, save, reload and explicit reopen. The effect test then checks gesture publication, undo and redo. Instruments have no input monitor. The [MCP workflow](../../tests/mcp/vst3_workflow.py) checks conflict latency, editor reads, audio recovery and instrument gestures. See [reproduction](#reproduce).

Local x64 MSVC 19.44 Release at `02ba6bf`, using the desktop-release preset with a separate build directory. PASS for both editor tests and production desktop workflow. The normal open and reopen samples include worker launch, vendor initialization and presentation. Private commit is the process counter after showing the window. Fresh reads and unchanged checkpoints below use the workspace proxy after each manual reopen, in microseconds.

| ABI fixture | Open ms | Private bytes | Fresh differs µs | Checkpoint µs |
| --- | --- | --- | --- | --- |
| Effect | 630 / 540 | 95,604,736 / 95,457,280 | 41–183 | 26–34 |
| Instrument | 637 / 659 | 111,861,760 / 111,992,832 | 349–584 | 173–369 |

Opening returned to the workspace in 48–130 µs. Longest measured editor call on the KJ message thread was 99,843 µs for a hung capture. The 100 ms response deadline covers one editor, including any outstanding tick and restore. It does not bound disk access, project publication or the whole message loop. MCP adds pipe and worker scheduling. The workflow tests render, insert removal and undo separately against a one-second client guard. Slow or incompatible editors can report a conflict without being killed.

Before the fix, a temporary fake effect session on the #109 workspace saw zero captures or comparisons across Save, render admission and project close. The permanent production desktop test requires both captures and a render conflict. Keep this separate from processor fault recovery.

Owner checks remain open for commercial instruments and effects, a WebView2 editor, taskbar and Alt+Tab, nested dialogs, physical keyboard and mouse, focus on close and mixed-DPI displays. Check Space in a vendor field and in the arrangement separately. Test a slow preset before discarding any real work.

## Integration review

Review of `000b0cb` found three gaps between the fixtures and a real song. The current source replaces the values quoted in the older sections below.

| Gap at `000b0cb` | Change | Check |
| --- | --- | --- |
| Eight children per desktop. An edit during playback overlaps two graphs, so five plug-ins exceeded the budget and preparation failure stops playback. Nine could not play. | 128 children, the processor domain's capacity, plus a free commit check before each launch. | `vst3-isolation-faults` runs twelve effect instances at once and still refuses work over the limit. |
| Three missed callbacks latched hung, 4 ms at 64 frames. A short stall muted a healthy plug-in until a manual restart. | Misses must span 500 ms of callback time. | `isolation-protocol` covers recovery just under the window and a hang at its end. The graph test hangs both fixture types. |
| Children processed at normal priority while the audio callback waited. | Live children process at time-critical thread priority. Offline children do not. | NOT RUN under load on physical hardware. |

## Isolated instruments and effects

Source `a23c18baf384cb2e65520b5a35325a0329bb570a`, plus a two-track test extension at `571b7501bbcbdc60b2dc12ab79108da6e474e700`. Windows x64 MSVC Release, [reproduction commands](#reproduce). The [recovery workflow](../../tests/mcp/vst3_workflow.py) connects a controller and a read-only client to the production workspace in verification mode. A synthetic endpoint drives playback at 48 kHz and 512 frames. Two fixture devices on track 1 receive distinct one-shot failure events.

| Check | Result | Evidence |
| --- | --- | --- |
| `cmake --build --preset desktop-release --parallel 6` and `ctest --preset desktop-release -L vst3` | PASS | Six tests. The desktop admits both fixture classes in children. The ABI workflow covers instrument state, parameters, repeated pitches and stereo audio. The [production graph](../../tests/vst3/isolation_probe.cpp) compares the whole PCM16 WAV against the local reference. Both SHA-256 values were `7ca756d928c87064203a3fd2a6deb3ddef616f566c260486c03d81c3b69b906a`. Exit and hang in either offline processor abort export without publishing a WAV. |
| `ctest --preset desktop-release -LE vst3` | PASS | All 21, including live, portable priming, shared deadlines through inserts and split blocks, recovery and architecture tests. |
| `ctest --preset desktop-release -R '^vst3-isolation-faults$' --output-on-failure` at `571b750` | PASS | 25.32 seconds. After the first track's insert fails, trigger its instrument as well. In both exit and hang cases the second instrument remains healthy and each output sample matches its solo reference. |
| `ctest --test-dir .local/build/fxdebug -R vst3-isolation-faults --output-on-failure` and `python tests/mcp/vst3_workflow.py --recovery-only` at `571b750` | PASS | Local MSVC Debug two-track test in 175.38 seconds and both live devices recovered after exit and hang. See the [fixture arguments](#reproduce). |
| `go test -count=1 ./...` and `python -m unittest discover -s tests/mcp` | PASS | Worker inventory, routing discovery and client tests. |
| `tools/test-mcp.ps1` | PASS | All 14 workflows. Session status and the three live reads agree on the fault and a healthy peer. Permission, wrong type, stale generation and healthy restart requests fail. Restart from MCP after exit 71 and from each panel after a hang restores the committed levels and a master peak of 0.125. |
| History and save in the same workflow | PASS | Revision, dirty flag and undo/redo availability stay unchanged. Save while faulted, compare the reopened project, undo and redo the edit, reopen and bypass the retained slot. |
| `pwsh -File tools/generate-agent-state.ps1 -Headless .local/build/desktop-msvc/bin/kj-headless.exe` | PASS | No inventory drift. Both selectors are runtime methods in routing discovery. |
| [CI](https://github.com/gabrielezed/kj-daw/actions/runs/51006794850) at `a23c18b`, `pwsh -File tools/check-docs.ps1` and [build and test commands](#reproduce) | PASS | All five jobs. Linux Release, ASan/UBSan, worker including race checks, Windows Release package and MSVC Debug. All 27 Windows tests passed. The 14 MCP workflows included the four forced failures, panel and controller recovery, candidate and committed renders. |
| Windows CI hardware audition and playback | BLOCKED | No usable audio driver on the runner. The forced-fault workflow uses the synthetic endpoint. |
| Physical audio deadlines, commercial plug-ins, isolated editors and independent fault injection into every analysis and candidate job | NOT RUN | Editor isolation is outside this increment. Job types share the checked render loop. |

Local `recovery.json` values from `a23c18b` follow. Each outage added one fault and one underrun. Both counters survived replacement. Generations identify instances within this workspace only.

| Target | Failure | Playing ticks before / during | Generation before / after restart | Cumulative faults / underruns |
| --- | --- | ---: | ---: | ---: |
| Insert 63 | Exit 71 | 61 / 266 | 4 / 5 | 1 / 1 |
| Insert 63 | Hang | 1310 / 1556 | 5 / 6 | 2 / 2 |
| Instrument, slot 0 | Exit 71 | 2293 / 2498 | 3 / 7 | 1 / 1 |
| Instrument, slot 0 | Hang | 3911 / 4157 | 7 / 8 | 2 / 2 |

FAIL during development after `e99dbc5`. The comparison test kept both live graphs while opening export, exhausting the eight reservations. Drain the comparison domain first. In a separate failure a hung insert used the entire remaining deadline, silencing a healthy instrument on the next track. Each synchronous wait now uses at most half the remaining interval. This leaves scheduling room without guaranteeing downstream deadlines under load.

The Release full-period probe measured synchronous round-trip p99 of 22.2 / 26.9 / 36.5 µs for instruments and 16.7 / 16.0 / 25.9 µs for effects at 64 / 128 / 256 frames. Neither mode missed a full period. The single-instance probe does not test the tighter live deadline.

[Windows CI Debug](https://github.com/gabrielezed/kj-daw/actions/runs/51006794850/job/157472902359) at `a23c18b` repeated the full-period experiment at 48 kHz, 512 blocks per row. Times are µs. Startup across these rows was 3.07–3.14 seconds per effect and 3.41–3.62 seconds per instrument.

| Fixture | Frames | Synchronous round trip p50 / p99 | Pipeline completion p50 / p99 | Pipeline parent p99 | Misses sync / pipeline |
| --- | ---: | ---: | ---: | ---: | ---: |
| Instrument | 64 | 74.8 / 180.6 | 61.3 / 116.4 | 28.9 | 0 / 0 |
| Instrument | 128 | 89.3 / 174.9 | 74.9 / 157.7 | 25.2 | 0 / 0 |
| Instrument | 256 | 111.3 / 216.2 | 90.0 / 182.4 | 42.2 | 0 / 0 |
| Effect | 64 | 45.5 / 70.7 | 39.8 / 97.0 | 22.4 | 0 / 0 |
| Effect | 128 | 60.8 / 145.7 | 46.0 / 98.2 | 25.3 | 0 / 0 |
| Effect | 256 | 85.5 / 183.2 | 62.6 / 127.7 | 48.2 | 0 / 0 |

## Desktop recovery and public API

Source `fe2de67dd3443eff8d1c3328f026f353b7eafbdb`. Windows x64 Release with MSVC 19.44, JUCE 8.0.13 and the [commands below](#reproduce). The [MCP workflow](../../tests/mcp/vst3_workflow.py) connects two clients to a real verification workspace over the live pipe. A test endpoint drives the desktop callback at 48 kHz with 512-frame buffers. Only the fixture observes the one-shot failure events. The FX control and live operation use the production transport.

| Check | Result | Evidence |
| --- | --- | --- |
| `cmake --build --preset desktop-release --parallel 6` and `ctest --preset desktop-release -L vst3` | PASS | Six tests. The isolated and local PCM16 exports again matched byte for byte with the SHA-256 below. The two-track graph check compares every surviving sample with the unaffected path. The five-second watchdog and crash leave no WAV. |
| `ctest --preset desktop-release -LE vst3` | PASS | All 21, including the live desktop. The portable effect test checks silence after rebuild, independent offline state, receipt of audio after replacement and refusal to swap during consumption. |
| `tools/test-mcp.ps1` | PASS | All 14 workflows including VST3 recovery. `session.describe` and all three list reads agree on mode, identity, generation, fault, reason and counters. A read-only client receives a permission error. Wrong type, stale generation and healthy targets fail. The accepted runtime operation reports `restarting`. |
| Crash in process, exit 71 | PASS | `recovery.json` recorded generation 2 faulted, one fault and one underrun. Playback advanced from tick 40 to 266. The insert produced silence. MCP restored the committed 0.25 gain in generation 3, with measured master peak 0.0625. |
| Hang in process | PASS | Generation 3 hung, cumulative faults and underruns both 2. Playback advanced from tick 1392 to 1658. The FX Restart control restored the same peak in generation 4. |
| Save, history and bypass | PASS | Save while faulted, reopen and compare the complete project. Revision, dirty state, undo and redo availability survive both restarts. Undo removes the committed gain, redo restores the snapshot. Reopen in the workspace and bypass from the FX row, preserving slot ID and state. |
| `go test -count=1 ./...` and `python -m unittest discover -s tests/mcp` | PASS | Worker and Python tests. |
| `pwsh -File tools/generate-agent-state.ps1 -Headless .local/build/desktop-msvc/bin/kj-headless.exe` and `pwsh -File tools/check-docs.ps1` | PASS | Generated inventories unchanged. The new action is a runtime selector discovered with routing. |
| Hardware deadline compliance, commercial chains, instrument and editor isolation | NOT RUN | A synthetic endpoint proves transport and session behavior. Original editors and instruments still execute in KJ. |

The full-period Release probe measured synchronous effect round-trip p99 of 23.6 / 25.0 / 32.8 µs at 64 / 128 / 256 frames. No full-period misses in these rows. The 128-frame maximum reached 2340.9 µs, above the 2000 µs shared live budget. Single-instance measurements cannot certify a loaded graph.

FAIL during development on the working tree after `c80646c`. MSVC rejected a hidden helper name in the FX panel. Qualifying the call fixed the build. The Release checks above include that correction.

[Linux Release and ASan/UBSan at `fe2de67`](https://github.com/gabrielezed/kj-daw/actions/runs/50890348298) both **FAIL** at compile time. Catch2 decomposed a float comparison with an integer literal, triggering GCC `-Werror=conversion`. The only change in `6db10bd1254695d9deab20a0835da9f71755e528` was to use `0.f` in that assertion. Local MSVC Release `cmake --build --preset desktop-release --target kj-tests --parallel 6` and `ctest --preset desktop-release -R '^unit$|isolation-protocol'` **PASS** on the corrected source. Both Windows jobs for `fe2de67` were superseded by this push. Three consecutive Release repetitions of `tests/mcp/vst3_workflow.py --recovery-only` on `6db10bd` also **PASS**. Use the same desktop, ABI fixture paths and worker as `tools/test-mcp.ps1`.

[CI on the corrected source `6db10bd`](https://github.com/gabrielezed/kj-daw/actions/runs/50891005959)

| Check | Result | Command and scope |
| --- | --- | --- |
| [Linux Release](https://github.com/gabrielezed/kj-daw/actions/runs/50891005959/job/157087603345) | PASS | `ctest --preset release` passed all 13, including the callback dependency audit and portable protocol. |
| [Linux ASan/UBSan](https://github.com/gabrielezed/kj-daw/actions/runs/50891005959/job/157087603460) | PASS | `ctest --preset asan-ubsan` passed all 12. |
| [Worker](https://github.com/gabrielezed/kj-daw/actions/runs/50891005959/job/157087603454) | PASS | `go vet ./...`, `go test ./...`, `go test -race ./...` and cross-builds. |
| [Windows package](https://github.com/gabrielezed/kj-daw/actions/runs/50891005959/job/157087603187) | PASS | `cmake --build .local/build/package --config Release --target kj-desktop` with `BUILD_TESTING=OFF`. |
| [Windows MSVC Debug](https://github.com/gabrielezed/kj-daw/actions/runs/50891005959/job/157087602664) | FAIL | `ctest --test-dir .local/build/msvc-debug -C Debug --output-on-failure` reported a fault in `vst3-isolation-faults`. The other 26 tests passed. MCP was blocked by this failure. |

### Debug startup stack

Local Debug reproduced the failure on `6db10bd`. A temporary exception trace identified `0xc00000fd` (stack overflow) in `__chkstk` on entry to `export_wave`. MSVC Debug reserved the stack space of multiple verification workspaces in `KJApplication::initialise` even on early exit. The extra fixture workspace reduced the space available to the nested export. `afe89c1cff27822f9a13c766ab60ebd098fc837d` gives each verification workspace heap ownership for its original scope. No diagnostic handler, stack limit change or export workaround ships.

| Check on `afe89c1` | Result | Scope |
| --- | --- | --- |
| Local MSVC Debug `ctest --test-dir .local/build/fxdebug -R vst3-isolation-faults --output-on-failure` | PASS | 110.80 s. Both WAV files again had the SHA-256 below. |
| Local MSVC Debug `tests/mcp/vst3_workflow.py --recovery-only` | PASS | The same live crash, hang, save, reopen, recovery and bypass assertions passed. |
| Local MSVC Release `cmake --build --preset desktop-release --parallel 6`, `ctest --preset desktop-release -L vst3` and `-LE vst3` | PASS | All 27 tests, including the desktop verification modes sharing the startup frame. |
| Local Release `tools/test-mcp.ps1` and `tools/generate-agent-state.ps1` | PASS | All 14 workflows. Generated agent state and desktop actions unchanged. |
| [Linux Release](https://github.com/gabrielezed/kj-daw/actions/runs/50895164853/job/157101314630) and [ASan/UBSan](https://github.com/gabrielezed/kj-daw/actions/runs/50895164853/job/157101314710) | PASS | Both Linux command sequences under [Reproduce](#reproduce). |
| [Worker](https://github.com/gabrielezed/kj-daw/actions/runs/50895164853/job/157101314556) and [package](https://github.com/gabrielezed/kj-daw/actions/runs/50895164853/job/157101314821) | PASS | Same worker and Windows packaging commands as above. |
| [Windows MSVC Debug](https://github.com/gabrielezed/kj-daw/actions/runs/50895164853/job/157101313967) | PASS | `ctest --test-dir .local/build/msvc-debug -C Debug --output-on-failure` passed all 27 tests, including `vst3-isolation-faults` in 101.10 s. `tools/test-mcp.ps1` passed including the effect crash, hang, runtime restart and FX recovery. |
| Documentation | PASS | `pwsh -File tools/check-docs.ps1` on the accompanying record and `git diff --check`. |

The `afe89c1` Windows CI timing repeat used 512 blocks per row at 48 kHz. Neither mode missed a full period. Synchronous FX startup took 3.90–3.91 s. Measurements are in microseconds.

| Fixture | Frames | Synchronous round trip p99 / max | Pipeline service p99 / parent p99 |
| --- | ---: | ---: | ---: |
| Effect | 64 | 112.0 / 409.6 | 102.7 / 22.8 |
| Effect | 128 | 240.0 / 399.3 | 118.5 / 38.6 |
| Effect | 256 | 215.1 / 393.5 | 184.1 / 45.2 |
| Instrument | 64 | 170.8 / 256.0 | 151.6 / 32.7 |
| Instrument | 128 | 252.9 / 411.6 | 177.5 / 32.4 |
| Instrument | 256 | 266.4 / 323.0 | 220.1 / 50.2 |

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
| Real desktop fault, runtime Restart, MCP observation and recovery | NOT RUN | The graph harness drives `mix_stereo` directly. The explicit restart check uses the probe link. See the later [desktop recovery checks](#desktop-recovery-and-public-api). |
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

- `vst3-isolation-faults` restores controlled effect presets. The disposable child exits in processing (71), restore (74) or editor creation (75), hangs indefinitely or sleeps 100 ms once. Check silent failed blocks, hung after three misses without a callback clock, late recovery, explicit restart with committed gain and fault count retention. Exit uses TerminateProcess to avoid interactive crash dialogs.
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
cmake --build --preset desktop-release --parallel 6
ctest --preset desktop-release -L vst3
ctest --preset desktop-release -LE vst3
Get-Content .local/build/desktop-msvc/isolation.tsv
Get-Content .local/build/desktop-msvc/isolation-faults.txt
cmake -G Ninja -B .local/build/fxdebug -DKJ_BUILD_DESKTOP=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build .local/build/fxdebug --target kj-desktop kj-vst3-abi-fixture_VST3 kj-vst3-effect-fixture_VST3 --parallel 6
ctest --test-dir .local/build/fxdebug -R vst3-isolation-faults --output-on-failure
Push-Location services/mcp-worker
go test -count=1 ./...
go build -o ../../.local/kj-mcp.exe ./cmd/kj-mcp
Pop-Location
python -m unittest discover -s tests/mcp
$env:KJ_MCP_SERVER = (Resolve-Path .local/kj-mcp.exe).Path
$d = '.local/build/fxdebug'
python tests/mcp/vst3_workflow.py --desktop "$d/kj-desktop_artefacts/Debug/KJ.exe" `
    --fixture "$d/kj-vst3-abi-fixture_artefacts/Debug/VST3/KJ ABI Instrument.vst3" `
    --effect "$d/kj-vst3-effect-fixture_artefacts/Debug/VST3/KJ ABI Effect.vst3" `
    --reports .local/reports/fxdebug --recovery-only
$build = '.local/build/desktop-msvc'
New-Item -ItemType Directory -Force "$build/bin/Release"
Copy-Item "$build/bin/kj-headless.exe" "$build/bin/Release/kj-headless.exe"
./tools/test-mcp.ps1 -Build $build -Configuration Release -Reports .local/reports/mcp-step5 -Server .local/kj-mcp.exe
```

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan && ctest --preset asan-ubsan
```
