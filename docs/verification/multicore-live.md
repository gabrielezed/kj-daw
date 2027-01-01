# Multicore live playback verification

ENGINE-001 phase 2 stage 4. This record covers the opt-in live scheduler, its deadline rule, status counters and silent-device measurements. Implementation revision c76dd505, test stability commit 534d57f2, plus this documentation commit. Build: Windows x64, MSVC 19.44.35207, Release, CMake 4.4.4. Machine: AMD Ryzen 7 5800X (8 physical cores, 16 logical processors), Windows 10.0.26300.0. Output endpoint for the device runs: "Altoparlanti (USB Sound Device)" at 48 kHz, driven through DirectSound with requested blocks 64, 128, 256 and 480 frames. Linux, ASan/UBSan and TSan are NOT RUN locally because this machine has no Linux/WSL; CI runs the Linux presets. **Follow-up:** the deadline race, export pool, work threshold, 48 kHz measurements and 30-minute run with edits, seeks, undo and version changes are in [multicore-followup.md](multicore-followup.md).

## Commands

```powershell
cmake --build --preset desktop-release --target kj-tests kj-headless kj-desktop
.local/build/desktop-msvc/bin/kj-tests.exe "[live-scheduler]"
.local/build/desktop-msvc/bin/kj-tests.exe "[scheduler]"
.local/build/desktop-msvc/bin/kj-tests.exe "*Mix graph*,*Benchmark serial*,*compensation*,*ROUTE-002*,*ROUTE-004*,*SEND-*,*notes*,*load meter*,*subnormal*"
.local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe --verify-multicore .local/multicore-verify
.local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe --verify-multicore-device .local/multicore-device-final 10 0
.local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe --verify-multicore-device .local/multicore-endurance 1 30
ctest --preset desktop-release -R vst3 -j 1 --output-on-failure
```

The device verification constructs a 16-track project of `kj.poly-synth` tracks, each holding a four-note chord (64 sounding voices), with 8 tracks carrying a `kj.drive` and a `kj.filter` insert (16 insert instances), over 5,760,000 ticks. It opens the real audio device silently, so the callback computes and measures the mix while the hardware output is cleared. Each case runs for 10 seconds; the device callback profile stores at most 4,096 samples, so the 64 and 128-frame profiles are the first 4,096 callbacks. `blocks` is that profile sample count; `scheduled` and `serial` count mix blocks (a callback can contain more than one when the device callback is larger than the 256-frame mix block). All runs report zero late callbacks and zero deadline fallbacks; `priorityFailures` is zero because the Windows MMCSS ("Pro Audio") request succeeded for every helper.

## Setting, status and lifecycle checks

- **Default and setting.** `tests/desktop/MulticoreVerification.cpp` (`--verify-multicore`) checks that the `Play the mix on several cores` Audio settings switch is off by default, that Audio settings does not open a device, that the switch drives `Transport::set_multicore_enabled`, that the preference `multicorePlayback` saves and restores, and that Restore Defaults turns it off.
- **Live integration.** The new unit file `tests/unit/mix_live_scheduler.cpp` covers the deadline fallback (worker 0 runs every node when the deadline is already expired; a live deadline schedules with helpers), zero allocations on the parallel `mix_stereo` path, deadline fallback counters, bit-exact output and peaks against `mix_stereo_reference` for both expired and future deadlines, and the three-active-track serial fallback. PASS: 4 test cases, 251 assertions.
- **Existing parity and scheduler tests.** `[scheduler]` PASS (8 cases, 25,915 assertions, including 100 repeated generated renders for 1/2/4/all workers; the fixture parity test uses 8 kHz over its first 3,840 ticks to keep the Windows Debug shard within its timeout); the existing mix, compensation, routing, sends, note, load-meter and subnormal set PASS (54 cases, 60,092 assertions).
- **Fake-device lifecycle.** `--verify-multicore` PASS: scheduled fake-device playback at 48 kHz / 128 frames, seek, edit, undo, mid-playback disable/re-enable, device changes to 44.1 kHz / 64 frames and 48 kHz / 480 frames, concurrent edits and setting toggles while a callback thread runs, and close under load (`begin_shutdown` drains without a stuck pool). The live gateway adds the same read-only `multicore` object to `device.status`, `transport.status` and `transport.meters`; the MCP tools pass those status objects through unchanged.
- **Deadline rule.** Helpers check the block deadline (three quarters of the hardware period) before popping a node and never push a popped node back; a node already popped is run and joined. Before the follow-up the push-back path broke the Treiber stack (ABA and `next_ready` race); [multicore-followup.md](multicore-followup.md) records the reproduction, fix and stress/TSan coverage. Worker 0 records a fallback, takes over the ready remainder and still joins any node already in flight, because an in-flight node owns processor and scratch state. The pool never blocks on a lock and never allocates in the callback, shown by concurrent-pool and future-deadline helper allocation tests; all scratch is prepared off-thread and pool participants are drained before plan retirement.
- **VST3 suites (sequential, never parallel).** Earlier sequential run: 7 of 8 tests passed (`vst3-abi-workflow`, `vst3-effect-workflow`, `vst3-folders-workflow`, `vst3-editor-workspace`, `vst3-isolation-probe`, `vst3-isolation-faults`, `vst3-effect-determinism`); `vst3-editor-isolation` failed with `outsider did not get the foreground` (the same environment-only editor focus failure seen before stage 4). Later sequential `-L vst3` run after endurance: 8 of 9 passed, adding `isolation-protocol`, with only the same `vst3-editor-isolation` environment failure.

## Silent device measurements

All numbers are microseconds per callback kernel. `serial` and `parallel` run the same project and device for 10 seconds. `late` is the count of callbacks over the nominal period; every row has 0 late callbacks and 0 deadline fallbacks. `p99` is the callback p99 before and after enabling the scheduler.

| Project | Tracks / inserts | Requested block | Backend / rate | Mode | Profile blocks | p50 | p99 | max | Late |
| --- | ---: | ---: | --- | --- | ---: | ---: | ---: | ---: | ---: |
| live-multicore | 16 / 16 | 64 | DirectSound / 48 kHz | serial | 4096 | 54 | 72 | 87 | 0 |
| live-multicore | 16 / 16 | 64 | DirectSound / 48 kHz | parallel | 4096 | 15 | 29 | 55 | 0 |
| live-multicore | 16 / 16 | 128 | DirectSound / 48 kHz | serial | 4096 | 105 | 113 | 147 | 0 |
| live-multicore | 16 / 16 | 128 | DirectSound / 48 kHz | parallel | 4096 | 26 | 51 | 78 | 0 |
| live-multicore | 16 / 16 | 256 | DirectSound / 48 kHz | serial | 1884 | 206 | 218 | 287 | 0 |
| live-multicore | 16 / 16 | 256 | DirectSound / 48 kHz | parallel | 1875 | 61 | 98 | 194 | 0 |
| live-multicore | 16 / 16 | 480 | DirectSound / 48 kHz | serial | 1000 | 390 | 484 | 527 | 0 |
| live-multicore | 16 / 16 | 480 | DirectSound / 48 kHz | parallel | 1001 | 99 | 140 | 337 | 0 |

At block 64 the callback p99 falls from 72 to 29 µs (p50 54 to 15 µs); at 128 from 113 to 51 µs (105 to 26); at 256 from 218 to 98 µs (206 to 61); at 480 from 484 to 140 µs (390 to 99). `deadlineMisses` is zero in every row. The theoretical speed-up for the same 16-track project is not printed by this desktop command; the offline bench table in [multicore-scheduler.md](multicore-scheduler.md) gives theoretical and real speed-up for the 4/8-track heavy fixtures and the device table above shows the latency improvement.

## 30-minute silent device run

PASS at 48 kHz on the native 480-frame DirectSound block with the scheduler enabled, on the same 16-track / 16-insert project over 5,760,000 ticks. The playhead advanced 3,456,000 ticks (exactly 30 minutes at 120 BPM). The run completed 180,000 callbacks: 360,000 live mix blocks (two per callback, since 480 exceeds the 256-frame mix block) all went through the scheduler, with 0 serial blocks, 0 deadline fallbacks, 0 late callbacks and 0 priority failures during the run. The callback profile over the first 4,096 callbacks recorded p50 99 µs, p99 151 µs and max 547 µs (`late=0`); `positionDelta=3456000`. The command included the 1-second-per-case table pass before endurance and exited 0 (`PASS: silent device multicore runs completed.`).

## Limits and open checks

- The real-device runs used one USB endpoint through DirectSound; WASAPI shared, exclusive, ASIO and other hardware were not measured. The device offered 480 frames on WASAPI shared and 64/128/256/480 on DirectSound, so all four requested sizes used DirectSound at 48 kHz; the 30-minute endurance run used the native 480-frame DirectSound block.
- Monitoring, previews and auditions stay serial; only arrangement playback (including version changeovers) uses the pool.
- Silent runs clear the hardware output; no audible listening test was done. Owner listening, real VST3 effects under the opt-in setting and other audio interfaces remain open.
- `pwsh` is absent locally, so `tools/check-docs.ps1` is run through the equivalent Windows PowerShell 5 copy; CI runs the official script. Full desktop tests on this machine retain the known unrelated `vst3-editor-isolation` foreground-focus failure.
