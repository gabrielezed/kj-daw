# MIX-002 plug-in delay compensation and seek reset, phase 1

Implements phase 1 of [ADR-031](../decisions/0031-serial-compensation-proposal.md), accepted by the owner on December 19, 2026. Branch `claude/project-thread-olyh7a` from main `b61bb1a`.

## Cloud results

Ubuntu 24.04 container, GCC 13 with `-Werror`, CMake 3.28, Ninja, Catch2 3.8.1 and JUCE 8.0.13 from their release tags. Dependencies were cloned from GitHub because the archive host refused the download, then passed with `FETCHCONTENT_SOURCE_DIR_CATCH2` and `FETCHCONTENT_SOURCE_DIR_JUCE`.

- PASS `release` preset, 11/11 CTests, including the new `[compensation]` cases in [compensation tests](../../tests/unit/compensation.cpp): the ADR example (19, 31, 7 and 5 frames give a 12-frame send edge, a 19-frame direct edge and D = 43), bypass at zero with no allocation, impulse alignment for block sizes 1, 7, 64 and 256, an exact `[A, B)` excerpt including its last sample, a direct track and a send against a delayed group, constant-time delay-line reset without replay and the 65,536-frame limit.
- PASS `asan-ubsan` preset, all CTests.
- PASS Linux desktop Debug build with tests under Xvfb, 16/16 CTests. The new `compensation-transport-workflow` drives the real transport callback with a fake device at 8 kHz and 64-frame blocks and an owner-affine 300-frame delay. Play holds explicitly silent output and the cursor until the owner clears history, exactly once and on the owner thread. A seek while both impulses are still inside the plug-in and the compensation line produces only silence afterwards. Restart presents the two paths as one impulse at output frame D + 10. A mutation that skipped the owner clear failed the workflow.
- NOT RUN here: Windows MSVC builds, the MCP workflows (including the new `kj_transport_latency` checks in [transport workflow](../../services/mcp/tests/transport_workflow.py)), VST3 fixtures and hardware. CI covers the Windows builds and MCP workflows.

## Manual Windows checks for the owner

Use the `KJ-windows-x64-release` artifact of the PR head and a disposable project copy.

1. Put a plug-in that reports latency (a linear-phase EQ or a look-ahead limiter) on one of two tracks that play the same drum loop. Open the FX chain: the readout shows the insert and chain delay and `PDC` with the total. Solo both and listen for flamming or comb filtering. Expected: none, identical to bypassing the plug-in apart from its processing.
2. Same with the plug-in on a group fed by one track and a second track going directly to the master, then on the master.
3. Put a long reverb (Pro-R 2) or a delay on a track. Play a hit, then seek or press Stop and Play while the tail rings. Expected: the old tail stops immediately and does not return after the seek. A short silence (D frames plus up to about 30 ms) before audio resumes is expected.
4. Change gain or pan during playback with a latent plug-in active. Expected: no gap or restart.
5. Export the full song and a selected range to WAV. Expected: the latent track aligns with the dry tracks, the file length matches the range and the end is not cut short.
6. With MCP, call `kj_transport_latency` and check the per-insert latency and edge delays against the FX readout.

Record PASS, FAIL or NOT RUN for each step with the build hash.

## Boundaries

Phase 1 deviations are listed in [ADR-031](../decisions/0031-serial-compensation-proposal.md#phase-1-implementation). The Pro-R 2 run-to-run variability in [MIX-002 Windows foundation](windows-mix-foundation.md) is not addressed here; phase 2 adds a probe for it (below).

## Phase 2: cascaded tails and the determinism probe

Effect tails now add up along each serial path: a track tail feeds its group chain and the master chain, fan-in takes the longest input, and the sum is capped at 10 seconds. An unknown or over-long tail is reported as truncated. Renders describe `effectTailFrames` and `effectTailTruncated`.

`KJ.exe --verify-effect-determinism "<effect .vst3>" "<disposable directory>"` (verification build) renders the same wet hit project with fresh plug-in instances, three times at 256-frame blocks and once each at 64, 97 and 128. It writes `result.txt` and ends with one `RESULT` line:

- `deterministic`: exit code 0.
- `fresh instances differ at a fixed block size`: the plug-in carries internal state or randomness; exit code 2.
- `block partitions differ`: processing depends on the host block size; exit code 2.

CTest `vst3-effect-determinism` runs it on the KJ ABI Effect fixture, which must be deterministic.

## Phase 2: dynamic latency and per-stage musical context

- A processor whose reported latency changes after activation invalidates the plan. The affected block is silent, playback stops and the compensation is rebuilt with the new latency; `transport.latency` counts it in `timingChanges` and the transport error reads "A plug-in changed its latency...". Renders and exports fail with a conflict instead of writing misaligned audio.
- Each effect stage receives the musical position of the audio it actually hears: the mix frame minus the delay ahead of it.
- Live delay rings share a 48 MiB pool across all live graphs; `transport.latency` reports `poolBytes` and `poolCapacityBytes`.
- PASS Linux release 11/11 CTests (new unit tests for the stage context and the timing change) and desktop Debug 16/16 under Xvfb (`compensation-transport-workflow` now also changes a fake plug-in from 300 to 200 frames during playback and checks the stop and the rebuild).

### Manual Windows checks for the owner

1. Run the probe on Pro-R 2 and attach `result.txt`.
2. Render a project with Pro-R 2 on a track routed to a group with a delay on the master. Expected: the export does not cut the reverb tail of the group or master chain.
3. With a plug-in that changes latency when you switch a mode (for example a linear-phase or look-ahead option), switch it during playback. Expected: playback stops, the status reports the latency change, and pressing Play again plays aligned with the new delay.
4. A tempo-synced delay on a group or the master behind a latent insert stays in time with the beat.

## Pro-R 2 determinism result (December 19, 2026)

The owner ran `KJ.exe --verify-effect-determinism` with a local Release verification build of 731132e on the installed Pro-R 2 module (the CI package is built without the verification flags).

- RESULT `fresh instances differ at a fixed block size: state inside the plug-in`.
- Fresh instances at 256-frame blocks differ from each other by up to 433 PCM16. Blocks of 64, 97 and 128 frames differ from 256 by 343 to 454, the same range, so block partitioning adds nothing beyond the instance-to-instance variation.
- Differences start around frame 2900 (about 60 ms), inside the reverb tail. The dry signal and the early part of the response are identical.

Conclusion: the run-to-run variability reported in [MIX-002 Windows foundation](windows-mix-foundation.md) comes from Pro-R 2 (most likely randomized modulation or diffusion seeded per instance), not from KJ's scheduling, compensation or block handling. Bit-exact comparisons of commercial reverbs are therefore not a valid gate; KJ's own exactness is gated with deterministic fixtures, and commercial plug-ins are checked for alignment, length and audibility.

