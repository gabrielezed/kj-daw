# Multicore follow-up verification

ENGINE-001 phase 2 follow-up: the blocking deadline ABA fix, export scheduler, real parallel parity tests, realistic 48 kHz measurements and live checks. Build: Windows x64, MSVC 19.44.35230.0, CMake 4.4.4, Release, AMD Ryzen 7 5800X (8 cores, 16 logical processors), Windows 10.0.26300.0. Linux and TSan were not run locally (no Linux/WSL on this machine); the `tsan` preset and CI run are in `.github/workflows/ci.yml`.

## Commands

```powershell
cmake --preset desktop-release -DCMAKE_TLS_VERIFY=0
cmake --build --preset desktop-release --parallel 4 --target kj-tests kj-headless
.local/build/desktop-msvc/bin/kj-tests.exe "[scheduler]"
.local/build/desktop-msvc/bin/kj-tests.exe "[live-scheduler]"
.local/build/desktop-msvc/bin/kj-tests.exe "[.mix-measure]"
.local/build/desktop-msvc/bin/kj-tests.exe "[.mix-export]"
.local/build/desktop-msvc/bin/kj-tests.exe "*Mix graph*,*Benchmark serial*"
```

## 1. Deadline ABA fix and TSan

The old `modules/audio/mix_pool.cpp` returned a popped node when the deadline passed and then pushed it back. The identical stress test on the old source (temporary revert of `mix_pool.cpp` at `9d833d96`) failed with the watchdog: `Scheduler stress watchdog: no progress at job 320` (exit 2). A standalone compile of the appendix stress program on the same old source also reported `BAD job 17606: twice=1 never=1` and `HANG at job 25227`. With the fix (deadline checked before `pop_ready`, a popped node always runs, never returned to the stack), the 10,000-job test in the suite passes and the 3-second standalone stress run completed 518,926 jobs with 0 bad, 166,947 deadline fallbacks and 19,231,207 helper nodes.

PASS: `kj-tests.exe "[scheduler]"` (12 cases, 34,606 assertions) and `kj-tests.exe "[live-scheduler]"` (8 cases, 7,909 assertions after shortening the evening-desktop mid-block window). The new stress test varies deadlines over the previous job length and includes expired jobs, with a 5-second no-progress watchdog. Helper-participation tests now warm the pool with a bounded two-branch job and repeat the real mix only while waiting for a helper node, so they stay deterministic on slow or oversubscribed CI runners without dropping the `helperNodes > 0` checks.

The `tsan` preset (`KJ_TSAN=ON`, `-fsanitize=thread`) and a Linux CI job running `[scheduler]` and `[live-scheduler]` were added. Local Linux/TSan: NOT RUN (no Linux/WSL on this machine). CI run link: [Core verification 53141672012](https://github.com/gabrielezed/kj-daw/actions/runs/53141672012) on code commit `f040472b` (all jobs green; later commits are documentation only). GCC warns that libstdc++ `std::atomic_thread_fence` is not instrumented by TSan, used by the device reading-feed headers; the GNU TSan build keeps that diagnostic non-fatal with `-Wno-error=tsan`, while the scheduler pool and its counters use atomic loads, stores, compare-exchange operations and `atomic::wait`. The build compiles and the two scheduler tags pass under ThreadSanitizer in CI.

## 2. Production export pool

`process_production_mix` now prepares its own `MixPool` (half the logical processors, capped at eight, normal priority helpers, never the live pool), prepares worker scratch before the loop, and passes the pool to `mix_stereo`. Files are byte-identical: the export checksum and the benchmark serial comparison are unchanged, and `evening-desktop` was added to the benchmark serial comparison.

PASS: hidden `[.mix-export]` on a generated 16-track project (poly synth 4-note chords, `kj.eq` + `kj.multiband` inserts, 48 kHz, 1,920 ticks; 103,680 emitted frames), three runs each. Before means the same build with `production_mix_workers()` returning 1 (no pool); after means the owned pool. The FNV-1a hash of the interleaved PCM16 bytes and the overrange counts are identical.

| Run | Before (no pool) ms | After (owned pool) ms | Frames | Hash | Overrange L,R |
| --- | ---: | ---: | ---: | --- | --- |
| 0 | 208.48 | 56.05 | 103,680 | `9f7f897f20dbe213` | 17,982 / 17,982 |
| 1 | 207.92 | 55.35 | 103,680 | `9f7f897f20dbe213` | 17,982 / 17,982 |
| 2 | 207.29 | 55.28 | 103,680 | `9f7f897f20dbe213` | 17,982 / 17,982 |
| Median | 207.92 | 55.35 | | | 3.76× faster |

PASS: `kj-tests.exe "*Mix graph*,*Benchmark serial*"` (3 cases, 799 assertions) compares the normal production export with the serial benchmark bit for bit on eight 48 kHz cases, now also on `evening-desktop`, and checks the mix graph derivation.

## 3. Parallel parity tests

- `evening-desktop.kj` (6 tracks) at 48 kHz now runs scheduled with helpers and matches the serial reference bit for bit, including peaks and captured track/group outputs/sources. The comparison window starts at tick 3,840 where four tracks carry notes.
- The 100-repeat generated parity test schedules projects on every platform, with counts that depend on the standard library's `std::uniform_int_distribution`: on Windows x64 it reports `scheduledProjects=2/10`, `scheduledCalls=20/100`, `scheduledBlocks=6166` and `serialBlocks=8090`, while Linux CI reports `scheduledProjects=1/10`, `scheduledCalls=10/100`, `scheduledBlocks=360` and `serialBlocks=11062` for the same fixed seeds. Helper node counts depend on thread wake-up timing (for example `17583 / 27706 / 41310` for 2 / 4 / 16 workers in the final local run, and `0` for 1 worker). It asserts `scheduledBlocks > 0` and `helperNodes > 0` in the test cases meant to be parallel.
- Heavy 4-track and 6-track fixtures assert `scheduledBlocks > 0` and `helperNodes > 0`.
- Deadlines expiring in the middle of a block are compared bit for bit on `evening-desktop` at 48 kHz (blocks 64, 128, 256, 480 pair) and on a 4-track heavy project at 48 kHz with deadlines sweeping from expired through 0.25× to 2× the previous block duration; both tests assert scheduled blocks, helper nodes and deadline fallbacks.

## 4. Realistic 48 kHz measurements

Release 48 kHz measurement on a quiet machine, 8 workers (hardware_concurrency() / 2), three passes per row: a serial pass, a pass with a spare pool and the block deadline (three quarters of the hardware period) and the serial node profile for the theoretical speed-up. Rows with `work < 25` stay on the plain serial path even when a pool is supplied, so their p50/p99/real columns are a second serial pass and differ only by run-to-run noise; they do not show scheduler cost or gain. Block 480 is a device callback pair of 256 + 224 mix blocks. `work` is the off-callback work score. `Late` counts callbacks over the block period, `Fallbacks` counts deadline fallbacks; times are microseconds.

| Project | Tracks | Workers | Block | Work | p50 µs | p99 µs | Max µs | Late | Fallbacks | Theoretical | Real | Serial p99 µs | Serial p99 / period |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| evening-desktop | 6 | 8 | 64 | 27 | 6.1 | 8.9 | 23.0 | 0 | 0 | 2.45 | 1.16 | 13.3 | 0.01 |
| evening-desktop | 6 | 8 | 128 | 27 | 10.3 | 14.9 | 20.7 | 0 | 0 | 2.45 | 1.33 | 25.9 | 0.01 |
| evening-desktop | 6 | 8 | 256 | 27 | 20.0 | 29.5 | 35.8 | 0 | 0 | 2.45 | 1.39 | 51.2 | 0.01 |
| evening-desktop | 6 | 8 | 480 | 27 | 37.5 | 54.2 | 61.0 | 0 | 0 | 2.45 | 1.40 | 95.7 | 0.01 |
| after-hours | 5 | 8 | 64 | 6 | 2.4 | 6.0 | 17.2 | 0 | 0 | 2.69 | 0.99 | 6.0 | 0.00 |
| after-hours | 5 | 8 | 128 | 6 | 4.6 | 11.7 | 16.3 | 0 | 0 | 2.69 | 0.99 | 11.6 | 0.00 |
| after-hours | 5 | 8 | 256 | 6 | 8.9 | 22.9 | 28.8 | 0 | 0 | 2.69 | 0.99 | 22.7 | 0.00 |
| after-hours | 5 | 8 | 480 | 6 | 17.4 | 54.6 | 78.9 | 0 | 0 | 2.69 | 1.03 | 69.6 | 0.01 |
| yard-signal | 4 | 8 | 64 | 9 | 2.6 | 8.0 | 15.1 | 0 | 0 | 2.36 | 0.87 | 5.1 | 0.00 |
| yard-signal | 4 | 8 | 128 | 9 | 4.8 | 9.7 | 17.7 | 0 | 0 | 2.35 | 0.99 | 9.6 | 0.00 |
| yard-signal | 4 | 8 | 256 | 9 | 9.3 | 19.3 | 29.9 | 0 | 0 | 2.36 | 1.00 | 18.9 | 0.00 |
| yard-signal | 4 | 8 | 480 | 9 | 17.6 | 35.4 | 48.9 | 0 | 0 | 2.31 | 0.99 | 34.9 | 0.00 |
| harbor-signals | 3 | 8 | 64 | 20 | 5.7 | 7.2 | 16.6 | 0 | 0 | 1.58 | 1.14 | 10.5 | 0.01 |
| harbor-signals | 3 | 8 | 128 | 20 | 11.1 | 13.9 | 25.2 | 0 | 0 | 1.58 | 1.00 | 14.9 | 0.01 |
| harbor-signals | 3 | 8 | 256 | 20 | 22.0 | 28.2 | 40.1 | 0 | 0 | 1.58 | 1.00 | 28.0 | 0.01 |
| harbor-signals | 3 | 8 | 480 | 20 | 41.2 | 52.2 | 70.3 | 0 | 0 | 1.58 | 1.00 | 52.6 | 0.01 |
| lantern-crossing | 3 | 8 | 64 | 12 | 3.0 | 6.2 | 15.6 | 0 | 0 | 2.49 | 0.98 | 6.2 | 0.00 |
| lantern-crossing | 3 | 8 | 128 | 12 | 5.8 | 12.0 | 19.0 | 0 | 0 | 2.48 | 0.99 | 12.0 | 0.00 |
| lantern-crossing | 3 | 8 | 256 | 12 | 11.3 | 23.7 | 32.5 | 0 | 0 | 2.48 | 0.99 | 23.6 | 0.00 |
| lantern-crossing | 3 | 8 | 480 | 12 | 21.2 | 44.4 | 52.6 | 0 | 0 | 2.48 | 1.00 | 45.0 | 0.00 |
| copper-coast | 3 | 8 | 64 | 20 | 4.5 | 7.2 | 14.5 | 0 | 0 | 1.88 | 0.99 | 7.2 | 0.01 |
| copper-coast | 3 | 8 | 128 | 20 | 8.7 | 16.0 | 27.1 | 0 | 0 | 1.87 | 0.98 | 13.9 | 0.01 |
| copper-coast | 3 | 8 | 256 | 20 | 16.9 | 27.4 | 42.6 | 0 | 0 | 1.87 | 0.99 | 27.3 | 0.01 |
| copper-coast | 3 | 8 | 480 | 20 | 46.1 | 98.9 | 103.6 | 0 | 0 | 1.89 | 0.72 | 92.8 | 0.01 |
| heavy32conv | 32 | 8 | 64 | 385 | 160.7 | 253.6 | 325.3 | 0 | 0 | 30.76 | 4.29 | 1240.3 | 0.93 |
| heavy32conv | 32 | 8 | 128 | 385 | 329.4 | 440.8 | 508.6 | 0 | 0 | 30.98 | 4.10 | 1835.5 | 0.69 |
| heavy32conv | 32 | 8 | 256 | 385 | 619.0 | 803.9 | 896.6 | 0 | 0 | 30.58 | 4.23 | 3904.2 | 0.73 |
| heavy32conv | 32 | 8 | 480 | 385 | 1189.6 | 1507.9 | 1555.7 | 0 | 0 | 29.87 | 4.11 | 6339.0 | 0.63 |
| uneven | 16 | 8 | 64 | 66 | 21.2 | 47.2 | 79.5 | 0 | 0 | 1.60 | 1.07 | 42.0 | 0.03 |
| uneven | 16 | 8 | 128 | 66 | 41.8 | 92.0 | 139.8 | 0 | 0 | 1.59 | 1.08 | 82.3 | 0.03 |
| uneven | 16 | 8 | 256 | 66 | 83.2 | 190.1 | 239.5 | 0 | 0 | 1.59 | 1.09 | 163.5 | 0.03 |
| uneven | 16 | 8 | 480 | 66 | 155.3 | 352.6 | 367.2 | 0 | 0 | 1.60 | 1.09 | 320.0 | 0.03 |
| routed | 8 | 8 | 64 | 92 | 44.6 | 66.4 | 100.6 | 0 | 0 | 2.53 | 1.55 | 86.9 | 0.07 |
| routed | 8 | 8 | 128 | 92 | 84.6 | 132.8 | 171.8 | 0 | 0 | 2.52 | 1.58 | 280.7 | 0.11 |
| routed | 8 | 8 | 256 | 92 | 171.9 | 271.2 | 297.1 | 0 | 0 | 2.52 | 1.48 | 331.6 | 0.06 |
| routed | 8 | 8 | 480 | 92 | 322.5 | 476.4 | 511.7 | 0 | 0 | 2.53 | 1.49 | 619.1 | 0.06 |
| waiting4x500us | 4 | 8 | 64 | 69 | 15604.7 | 16556.8 | 16590.2 | 750 | 750 | 3.99 | 3.99 | 64227.6 | 48.17 |
| waiting4x500us | 4 | 8 | 128 | 69 | 15587.2 | 16554.5 | 16600.5 | 375 | 375 | 3.99 | 3.99 | 64091.2 | 24.03 |
| waiting4x500us | 4 | 8 | 256 | 69 | 15640.6 | 16587.7 | 16607.5 | 188 | 188 | 3.99 | 4.00 | 63990.9 | 12.00 |
| waiting4x500us | 4 | 8 | 480 | 69 | 78421.2 | 80099.6 | 80224.7 | 100 | 200 | 3.98 | 1.60 | 127730.4 | 12.77 |
| idle4 | 4 | 8 | 64 | 1 | 0.4 | 0.9 | 3.7 | 0 | 0 | 1.00 | 0.77 | 0.4 | 0.00 |
| idle4 | 4 | 8 | 128 | 1 | 0.5 | 1.2 | 2.9 | 0 | 0 | 1.00 | 1.00 | 0.7 | 0.00 |
| idle4 | 4 | 8 | 256 | 1 | 1.0 | 2.2 | 2.5 | 0 | 0 | 1.00 | 0.80 | 1.0 | 0.00 |
| idle4 | 4 | 8 | 480 | 1 | 1.8 | 3.7 | 4.2 | 0 | 0 | 1.00 | 0.93 | 1.8 | 0.00 |
| light4 | 4 | 8 | 64 | 17 | 3.5 | 6.4 | 8.4 | 0 | 0 | 3.29 | 1.08 | 5.4 | 0.00 |
| light4 | 4 | 8 | 128 | 17 | 6.5 | 12.1 | 14.9 | 0 | 0 | 3.29 | 1.00 | 8.3 | 0.00 |
| light4 | 4 | 8 | 256 | 17 | 12.6 | 24.0 | 28.5 | 0 | 0 | 3.30 | 1.00 | 16.2 | 0.00 |
| light4 | 4 | 8 | 480 | 17 | 23.7 | 36.7 | 38.6 | 0 | 0 | 3.30 | 0.99 | 29.6 | 0.00 |
| idle5 | 5 | 8 | 64 | 1 | 0.3 | 0.7 | 1.0 | 0 | 0 | 1.00 | 0.80 | 0.3 | 0.00 |
| idle5 | 5 | 8 | 128 | 1 | 0.7 | 1.5 | 1.9 | 0 | 0 | 1.00 | 0.84 | 0.7 | 0.00 |
| idle5 | 5 | 8 | 256 | 1 | 1.0 | 2.1 | 2.6 | 0 | 0 | 1.00 | 0.91 | 1.0 | 0.00 |
| idle5 | 5 | 8 | 480 | 1 | 2.2 | 4.8 | 5.0 | 0 | 0 | 1.00 | 0.92 | 2.3 | 0.00 |
| light5 | 5 | 8 | 64 | 22 | 4.2 | 6.0 | 8.5 | 0 | 0 | 4.03 | 1.00 | 6.5 | 0.00 |
| light5 | 5 | 8 | 128 | 22 | 8.0 | 15.8 | 16.9 | 0 | 0 | 4.08 | 0.98 | 10.0 | 0.00 |
| light5 | 5 | 8 | 256 | 22 | 15.5 | 28.6 | 30.6 | 0 | 0 | 4.04 | 1.00 | 19.9 | 0.00 |
| light5 | 5 | 8 | 480 | 22 | 29.2 | 47.8 | 54.6 | 0 | 0 | 4.08 | 0.99 | 38.6 | 0.00 |
| idle6 | 6 | 8 | 64 | 1 | 0.3 | 0.7 | 0.9 | 0 | 0 | 1.00 | 0.79 | 0.3 | 0.00 |
| idle6 | 6 | 8 | 128 | 1 | 0.5 | 1.2 | 2.9 | 0 | 0 | 1.00 | 0.78 | 1.0 | 0.00 |
| idle6 | 6 | 8 | 256 | 1 | 1.0 | 2.3 | 2.4 | 0 | 0 | 1.00 | 0.94 | 1.8 | 0.00 |
| idle6 | 6 | 8 | 480 | 1 | 1.9 | 4.8 | 5.2 | 0 | 0 | 1.00 | 1.03 | 2.3 | 0.00 |
| light6 | 6 | 8 | 64 | 27 | 4.7 | 6.3 | 15.2 | 0 | 0 | 4.83 | 1.07 | 6.3 | 0.00 |
| light6 | 6 | 8 | 128 | 27 | 7.1 | 10.3 | 17.5 | 0 | 0 | 4.85 | 1.35 | 11.9 | 0.00 |
| light6 | 6 | 8 | 256 | 27 | 11.9 | 17.0 | 23.4 | 0 | 0 | 4.81 | 1.56 | 23.2 | 0.00 |
| light6 | 6 | 8 | 480 | 27 | 22.4 | 34.2 | 36.9 | 0 | 0 | 4.82 | 1.57 | 43.5 | 0.00 |
| idle7 | 7 | 8 | 64 | 1 | 0.3 | 0.7 | 2.7 | 0 | 0 | 1.00 | 0.75 | 0.3 | 0.00 |
| idle7 | 7 | 8 | 128 | 1 | 0.7 | 1.4 | 2.1 | 0 | 0 | 1.00 | 0.82 | 0.7 | 0.00 |
| idle7 | 7 | 8 | 256 | 1 | 1.0 | 2.6 | 2.8 | 0 | 0 | 1.00 | 1.03 | 1.3 | 0.00 |
| idle7 | 7 | 8 | 480 | 1 | 1.8 | 3.8 | 3.8 | 0 | 0 | 1.00 | 0.89 | 1.8 | 0.00 |
| light7 | 7 | 8 | 64 | 32 | 4.8 | 6.7 | 14.7 | 0 | 0 | 5.56 | 1.24 | 7.3 | 0.01 |
| light7 | 7 | 8 | 128 | 32 | 7.5 | 10.4 | 18.9 | 0 | 0 | 5.59 | 1.49 | 13.8 | 0.01 |
| light7 | 7 | 8 | 256 | 32 | 12.1 | 19.3 | 25.2 | 0 | 0 | 5.55 | 1.77 | 26.9 | 0.01 |
| light7 | 7 | 8 | 480 | 32 | 23.6 | 30.5 | 37.3 | 0 | 0 | 5.60 | 1.76 | 50.6 | 0.01 |
| idle8 | 8 | 8 | 64 | 1 | 0.3 | 0.7 | 1.1 | 0 | 0 | 1.00 | 0.77 | 0.3 | 0.00 |
| idle8 | 8 | 8 | 128 | 1 | 0.5 | 1.1 | 1.5 | 0 | 0 | 1.00 | 0.83 | 0.6 | 0.00 |
| idle8 | 8 | 8 | 256 | 1 | 1.0 | 2.2 | 2.3 | 0 | 0 | 1.00 | 0.78 | 1.0 | 0.00 |
| idle8 | 8 | 8 | 480 | 1 | 2.2 | 5.1 | 5.1 | 0 | 0 | 1.00 | 0.88 | 2.3 | 0.00 |
| light8 | 8 | 8 | 64 | 33 | 5.0 | 6.5 | 13.5 | 0 | 0 | 6.36 | 1.31 | 8.2 | 0.01 |
| light8 | 8 | 8 | 128 | 33 | 7.5 | 10.9 | 20.3 | 0 | 0 | 6.35 | 1.66 | 15.6 | 0.01 |
| light8 | 8 | 8 | 256 | 33 | 12.8 | 22.2 | 28.6 | 0 | 0 | 6.39 | 1.91 | 30.6 | 0.01 |
| light8 | 8 | 8 | 480 | 33 | 23.5 | 36.4 | 44.4 | 0 | 0 | 6.38 | 1.95 | 57.5 | 0.01 |
| heavy3conv | 3 | 8 | 64 | 56 | 49.2 | 75.9 | 113.9 | 0 | 0 | 2.98 | 1.64 | 129.3 | 0.10 |
| heavy3conv | 3 | 8 | 128 | 56 | 95.5 | 140.1 | 168.5 | 0 | 0 | 2.97 | 1.64 | 222.8 | 0.08 |
| heavy3conv | 3 | 8 | 256 | 56 | 191.1 | 275.9 | 313.7 | 0 | 0 | 2.98 | 1.64 | 425.0 | 0.08 |
| heavy3conv | 3 | 8 | 480 | 56 | 355.5 | 531.1 | 569.4 | 0 | 0 | 2.97 | 1.64 | 777.2 | 0.08 |

Bad or neutral results are included. Every row with `work < 25` (the repository fixtures `after-hours`, `yard-signal`, `harbor-signals`, `copper-coast`, `lantern-crossing`, the four-to-five-track light projects and the idle projects) never enters the scheduler; the second pass uses the same serial path, so ratios such as `yard-signal` 0.87x at block 64, `copper-coast` 0.72x at block 480, `harbor-signals` 1.14x at block 64 and the idle rows 0.75x-1.03x are single-run timing noise on sub-millisecond work, not scheduler regressions or speed-ups. The isolated waiting model falls back and misses the deadline on every block (750/750, 375/375, 188/188 and 100 late/200 fallbacks for 64/128/256/480) because a requested 500 us sleep is about 15.6 ms on the Windows timer; its 64/128/256 ratios are 3.99x-4.00x only because the serial reference waits for the same four sleeps, and the 480-frame pair is 1.60x instead of 4.00x. `uneven` has a worse p99 than serial at all four blocks (42.0 -> 47.2, 82.3 -> 92.0, 163.5 -> 190.1 and 320.0 -> 352.6 us) despite 1.07x-1.09x wall gain. `heavy32conv` reaches 4.1x-4.3x of the 29.9x-31.0x theoretical speed-up because its 32 equal track nodes share eight workers. Light projects with six to eight tracks (`work` 27-33) schedule and gain 1.07x-1.95x; the four- and five-track light projects (`work` 17 and 22) stay serial and their second pass is within 2% of the first.


## 5. Live checks

- **Thirty-minute run with operations.** PASS: `KJ.exe --verify-multicore-device .local\endurance-30-final 1 30` (exit 0) on the 16-track poly-synth project with 16 inserts at 48 kHz / 480 frames: 30 minutes, 360 operations (90 edits, 90 seeks, 90 undos, 90 version changes), 360,050 scheduled mix blocks, 0 serial blocks, 0 deadline fallbacks, 0 late callbacks, 4,096 callback profiles with p50 142 µs / p99 166 µs / max 187 µs, 4,960,595 helper nodes, 1,160,255 caller nodes and 0 priority failures. The 1-minute smoke run before it passed with 12 operations, 12,040 scheduled mix blocks, 0 late/fallbacks and helpers 174,590. The 30-minute run was made on the merged build before the final `f040472b` Wave Synth unaligned table-load fix, which is bit-identical in the `[wave-synth]` kernel and engine tests; the scheduler and live callback code are unchanged.
- **Crash and hang while workers run.** PASS: `An isolated plug-in that crashes or hangs while workers run returns bounded and blames only that link` in `[live-scheduler]`. Six nodes run on four workers; node 0 exits, node 1 stalls with a 2 ms fake live wait, four run normally. The crash link latches `ProcessorFault::exited` and `faults == 1`; the hang link latches `ProcessorFault::timeout` and `faults == 1` after the 500 ms callback span; the other four stay `none` with 0 faults; every node runs once per block; each callback returns below 200 ms; `scheduledBlocks == 4` and `helperNodes > 0`. Existing real-child isolation tests (`vst3-isolation-probe`, `vst3-isolation-faults`, `isolation-protocol`) remain the process-level evidence for crashes/hangs.
- **No lock on the audio thread.** PASS: `Two pools and a status reader never block the audio callbacks on a shared lock` in `[scheduler]` runs two pools and a status reader concurrently while each callback waits for the other pool's callback at a barrier; both complete every node once without timing out (a shared callback lock would serialize them and time out). The scheduler and status counters use only atomics; TSAN covers the same path in the Linux CI job.
- **Allocations with a future deadline and on helpers.** PASS: `Parallel callback with a future deadline allocates nothing on caller or helpers` in `[live-scheduler]`. The allocation counter is now process-wide atomic (not thread-local), the test first runs blocks until a helper node has run, then counts 16 scheduled blocks with a five-second deadline: 0 allocations, `scheduledBlocks` and `helperNodes` both advance, no deadline fallback. The expired-deadline allocation check remains 0 as well.
- **Device callback table (1 s per case at 48 kHz).** `DirectSound` on `Audio digitale (S/PDIF) (High Definition Audio Device)`, 16 equal synth tracks / 16 inserts, 0 late blocks and 0 deadline fallbacks in every row. Serial → parallel p50/p99 (max) µs: 64 frames 55/72 (98) → 15/31 (55); 128 frames 106/144 (146) → 36/62 (68); 256 frames 211/279 (280) → 82/107 (108); 480 frames 393/521 (527) → 142/178 (182). The scheduled path recorded 2936, 643, 187 and 202 blocks against 3075, 633, 197 and 200 serial mix blocks (two 256+224 mix blocks per 480-frame callback).

## Limits and open checks

- VST3 fixtures were measured through an isolated-link waiting model (the mixing thread waits while the child would compute), not through the real VST3 fixture projects under the scheduler; the real VST3 crash/hang isolation suites remain the evidence for process faults. This is a NOT RUN/BLOCKED difference from an end-to-end hosted VST3 fixture measurement.
- Real-device measurements use one USB DirectSound endpoint at 48 kHz. WASAPI shared/exclusive, ASIO and other hardware were not measured. Audible listening is still the owner's check; the switch remains off by default.
- The 480-frame offline measurement is a device callback pair (256 + 224 mix blocks), because the mix block is 256 frames by contract.
