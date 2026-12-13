# RT-001 processor lifecycle verification

[PR #11](https://github.com/gabrielezed/kj-daw/pull/11) started this correction at 39b9ba0d16fde8c0a14e03a686a4959e23a2703d on codex/vst3-hosting, based on main 6ec7e37f055602f7d40654243c98156260f6d6f2. [Earlier evidence](windows-retained-processors.md) covers c8913f5. Clean source **3ce3a649908eed8adae78990ad7ce3077ca4c5e2**, Windows x64 build 26200, MSVC 19.44 Release, GCC 16.2 Release, JUCE 8.0.13, CMake 4.4.4. Build identity and build-evidence agree. Project 7, API 1, 63 operations, unchanged production catalog.

| Artifact | SHA-256 |
| --- | --- |
| MSVC KJ.exe | 2b527c4941d6ac6528f65ccc22df9749a404bd85e246739dc8d170be8be3011e |
| MSVC KJ Provider Verification.exe | c1274a73eeba2d16f37a081e70d1ead5b1f16f9903d73b6ffa91bb3dc54f1d43 |
| MSVC kj-headless.exe | 4b874b7ce77775e47cc2def40298adc4136ff727dfb0fc1bda6ab92535b9a46d |
| GCC kj-headless.exe | 07b3dfd2dab3f0fbdabde37bb036ba1e0c6918e3af47df5ce4184d14f690e90a |

## Lifecycle matrix

Separate JUCE processes with real message timers, explicit fixture barriers, per-step traces and an external watchdog. Device cases used silent verification on High Definition Audio S/PDIF stereo at 48 kHz, 480 samples. The test provider restores on construction and requires owner construction, activation, capture and destruction. Stop-aware preparation and delayed deactivation check that they run elsewhere. Process barriers are test-only.

| Case | Result and observation |
| --- | --- |
| Immediate and repeated Play | PASS. One pending intent, no ready plan while held. |
| Pause pending | PASS. Clears intent, explicit Play arms again. |
| Stop pending | PASS. Completion leaves transport stopped. |
| Pattern during preparation | PASS. Pending loop can be superseded by arrangement Play. |
| Pause, seek, resume | PASS. Processed arrangement paused, sought to tick 960 and resumed. |
| Loop seek and wrap | PASS. Sought to 3800 during preparation and observed processed position in first half after wrap. |
| Quiescent capture | PASS. Withdrew schedule and recovered identical configuration once. Subsequent edit invalidated receipt. |
| Mixer race | PASS. Changed pan inside held callback, acquisition count unchanged. Cursor advanced after rejected publication. |
| Stop and immediate replay | PASS. Intercepted processing, stopped and replayed, then observed processing again. |
| Audition | PASS. Independent preview produced nonzero samples while playing. Stop withdrew it. Closed with a second preview activated and playback running. |
| Same-rate restart | PASS. Closed and reopened actual endpoint during preparation. Epoch changed and Play stayed cancelled. Longest timer gap 428.583 ms includes driver restart, outside steady editing. |
| Replace project | PASS. Held preparation withdrawn. Replacement native plan ready and stopped. |
| Native to retained and failed activation | PASS. Observed failure and cleared intent. Explicit retry started playback. |
| Multiple supersessions | PASS. Ten structural and pan changes during held preparation. Old playback progressed, cancellation observed and only current generation accepted. Delay is in cooperative setup after construction. |
| Idle close | PASS. Activated without processing, retired once. |
| Construction failure | PASS. One attempt, no acquired instance, close completed. |
| Unserved live owner call | PASS. One queued at close, cancelled before factory entry. |
| Owner call plus active offline setup | PASS. Two reservations, one waiting and one held. Cancelled, destroyed on owner, no output published. |
| Workspace export | PASS. Real workspace close cancelled held export, drain step 39.130 ms, no published WAV. |
| Active replacement and slow release | PASS. Withdrew during intercepted processing. Four delayed releases outstanding, no early destruction. |
| Live and offline overlap | PASS. Independent streamed export and retained render with subsequent analysis during playback. |
| MCP shutdown | PASS. Reconnected and closed with one held job and two outstanding leases. |
| Non-returning worker | PASS for watchdog detection only. Hang marker reached, no exit in one second, child killed externally. In-process recovery BLOCKED. |
| Portable jobs | PASS. No-service rejection, queued cancellation, failure before acquisition, activation failure without deactivation, running cancellation, success and refusal of reservation 129. |

All completed modes recorded zero domain or lifetime violations. Counters below count successful acquisition, preparation entry, activation, process calls, capture, deactivation and destruction, in that order. Close is measured from the harness close request, separately from the Workspace continuation above.

| Mode | Counts | Cooperative cancellations | Close ms |
| --- | --- | --- | --- |
| lifecycle | 14 / 14 / 10 / 27 / 1 / 10 / 14 | 0 | 45.146 |
| workspace-close | 1 / 1 / 0 / 0 / 0 / 0 / 1 | 1 | 4.514 |
| owner-close | 1 / 1 / 0 / 0 / 0 / 0 / 1 | 1 | 5.098 |
| idle-close | 1 / 1 / 1 / 0 / 0 / 1 / 1 | 0 | 24.087 |
| failed-close | 0 / 0 / 0 / 0 / 0 / 0 / 0 | 0 | 4.997 |
| queued-close | 0 / 0 / 0 / 0 / 0 / 0 / 0 | 0 | 4.525 |
| retire-close | 4 / 4 / 4 / 16 / 0 / 4 / 4 | 0 | 100.725 |
| dense | 639 / 639 / 638 / 160440 / 0 / 638 / 639 | 1 | 37.711 |
| retained MCP | 6 / 6 / 4 / 7770 / 0 / 4 / 6 | 2 | 39.846 |

Lifecycle thread ID hashes were 18192027059287495225 for owner, 122590694481947675 for last preparation, 17620100032246372263 for audio and 14504656306812019882 for release. Actual thread IDs are compared in the fixture.

## Sustained replacement

The dense test enforces thresholds in tests/providers/lifecycle.hpp before reporting PASS. Two retained lanes plus one native fixture with 32 notes per lane and 32 repeats started playback. Four retained plus one native with 45 repeats produced 4,320,000 export frames alongside retained rendering. Analysis consumed completed audio. Then four retained plus one native, 96 notes per two seconds and 128 repeats produced 61,440 scheduled occurrences, 49,152 retained, 384 retained edges/s. After the burst, edits were spaced at least 200 ms apart with 5 ms preparation delay and 8 ms deactivation per instance.

| Measurement | Acceptance | Observed |
| --- | --- | --- |
| Run and repeated edits | 32 s and at least 20 rounds | 156 rounds |
| Control update excluding snapshot creation | at most 100 ms | 96 microseconds max |
| Timer gap | at most 250 ms | 12.453 ms max |
| Request to observed current plan including supersession | at most 500 ms | 75.237 ms max |
| Last burst submission to observed cancellation | at most 250 ms | 4.507 ms |
| Owner service stage | at most 10 ms | 9 microseconds max |
| Retirement after handoff | at most 500 ms | 38.957 ms max |
| Outstanding and retiring | 128 total capacity | peak 10 reserved, 5 retiring |
| Callback kernel | zero over 10 ms | 3,201 samples, p50 17, p99 21, max 30 microseconds, zero over |
| Shutdown | at most 2 s | 37.711 ms |

Peak working set 53,329,920 bytes across the process. Selected snapshot storage 7,848 bytes including project, track, placement and first note vector capacity. Fixture instance 136 bytes. These last two estimates exclude other heap allocations. Retiring depth includes in-flight work. One queued owner request was observed in the close barriers. No separate continuous owner FIFO maximum. Kernel timing excludes scheduling jitter. NOT RUN physical underrun measurement, other endpoints, endurance, audible transition review or third-party performance.

## External client and regressions

PASS independent SDK client through MCP and actual desktop IPC. Discovered and assigned the fixture, changed level, observed revision 1 stopped with pendingPlay true, preparation preparing, requested generation 4, active generation 0 and planAvailable false. Tested pending cancellation, grant revocation, subsequent authorized start, candidate render and analysis with peaks 0.4 and 0.2 while committed level stayed 0.2, commit, undo, job cancellation, revocation, reconnect and close. Three live and three offline acquisitions. Separate pulse workflow passed.

PASS 19/19 MSVC and 11/11 GCC groups including source and target boundaries, provider-free link, native instruments, samples and assets, MIDI, patterns, timing, mixer, long-form export, parity, persistence, recovery and applicable Windows desktop and IPC groups. All seven WAV SHA-256 values matched the preserved EXPORT-001 manifest using historical mono for 1–3 and stereo for 4–7. The earlier retained probe also matched memory.wav e487ccb93e7be31ace0c646f6cf002553528e6a16caa4184841049c3fd99e886 with four instances created and destroyed.

Development FAIL cases included cancellation racing queued dispatch, incorrect burst barrier ordering, premature end of sustained editing and the harness treating injected construction failure as unexpected. Rechecked stop on claim, synchronized on cancellation and corrected progress and expected-error checks. All passed on clean source. NOT RUN ThreadSanitizer on Windows. Local toolchains lack a configured TSan target. [Linux and Windows CI](https://github.com/gabrielezed/kj-daw/actions/runs/49162440658) includes ASan and UBSan, which do not detect general data races.

## Reproduction

Run in an initialized x64 MSVC environment and a GCC shell respectively, with pinned dependency caches or normal preset dependency resolution. Use fresh output directories. Local evidence is under .local/reports/affine-final and the two build trees.

```powershell
cmake --preset desktop-release -B .local/build/affine-ms -DCMAKE_CXX_COMPILER=cl
cmake --build .local/build/affine-ms --parallel 5
ctest --test-dir .local/build/affine-ms --parallel 3 --output-on-failure --output-junit final.xml
cmake --preset release -B .local/build/affine-gcc -DCMAKE_CXX_COMPILER=c++
cmake --build .local/build/affine-gcc --parallel 3
ctest --test-dir .local/build/affine-gcc --parallel 3 --output-on-failure --output-junit final.xml
$exe = ".local/build/affine-ms/kj-provider-test-desktop_artefacts/Release/KJ Provider Verification.exe"
$out = ".local/reports/affine-final"
python tests/providers/watchdog.py $exe $out workspace-close owner-close hang lifecycle idle-close failed-close queued-close retire-close dense
$env:PYTHONPATH = "$PWD/services/mcp"
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/retained_workflow.py --desktop $exe --reports $out
& .local/mcp-venv/Scripts/python.exe services/mcp/tests/provider_workflow.py --desktop $exe --reports $out
& $exe --verify-retained "$out/memory" | Out-Host
```

**Generic admission PASS** for the [cooperative contract](../engineering/processor-lifecycle.md). RT-001 remains PARTIAL. PLUGIN-001 is READY for actual VST3 implementation. External scanning, vendor execution, editor and owner review remain untested and unavailable.
