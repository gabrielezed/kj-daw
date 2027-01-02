# Phase analysis and Align review verification

MIX-013 (#332) review round and #349. Implementation source: `787380970c88fc77513c89bc245ad93663593767` on `deepseek/phase-5`. Build and
measurements: Windows 11 Pro x64 build 26300, AMD Ryzen 7 5800X (8 cores, 16 logical processors), MSVC 19.44.35230,
CMake Release `desktop-release`. Linux, WSL and sanitizer presets were **NOT RUN** locally (no Linux or WSL on this
machine); the `debug`, `asan-ubsan` and CI jobs remain the remote checks.

## What this round changes

- Phase measurement v2 computes 31 `PhaseBandLevel` values and an energy-weighted measured `sumDb` for every
  measurement. Pairs are ordered worst first by the lowest measured `sumDb` over clear measurements; a clear pair needs
  correction for opposite heard polarity or `sumDb <= -1 dB`. Summary spectra are transformed once per distinct window
  position and interval clip and shared by all pairs; progress advances for every summary window position and every
  curve window.
- `tracks.align-phase` evaluates the floor and ceiling start ticks of the ideal frame start globally, orders candidates
  by least lost frames and then smallest tick delta, drops edge frames only when every active and inactive take peaks at
  or below -40 dBFS, keeps group/overlap/cut lengths, and reports regions, lost start/end frames and peak dBFS in
  `alignments` receipts and previews.
- The Phase panel accepts bars and beats, shows UTF-8 names, draws summary band curves for any selected pair, writes the
  measured loss in the grid with red only for `needs-correction`, preserves the chosen section across edits, previews
  suggestions through `Transport::audition_project`, shows the alignment loss before pressing, and refuses ambiguous
  multi-measurement alignment with an explicit reason.
- `LiveSession::revoke` keeps the musician's phase job and its shared result; a full kept-job table refuses with a limit
  error instead of dropping the oldest job; replacing the project cancels previous-generation jobs; and analysis of a
  named render section copies the render description before reading its range (#349).

## Automated checks

| Check | Command | Result |
| --- | --- | --- |
| Build | `cmake --build --preset desktop-release --target kj-headless kj-tests kj-desktop kj-phase-bench -- -j 1` | PASS |
| Phase unit and contract tests | `kj-tests.exe "PHASE-*"` | PASS, 14 cases, 1,059 assertions |
| Align unit and contract tests | `kj-tests.exe "ALIGN-*"` | PASS, 13 cases, 152 assertions |
| Desktop panel (existing) | `KJ.exe --verify-phase .local/phase-verify` | PASS |
| Desktop follow-up panel | `KJ.exe --verify-phase-followup .local/phase-followup-verify` | PASS |
| Desktop job lifecycle | `KJ.exe --verify-phase-jobs .local/phase-jobs-verify` | PASS |
| Headless workflow | `python tests/integration/phase_workflow.py .local/build/desktop-msvc/bin/kj-headless.exe` | PASS (`phase workflow ok 48 1000`) |
| Live and MCP phase workflow | `python tests/mcp/phase_workflow.py --desktop ... --worker .local/kj-mcp.exe` | PASS |
| Live and MCP section analysis (#349) | `python tests/mcp/phase_section_workflow.py --desktop ... --worker .local/kj-mcp.exe` | PASS (phase section ticks 960..2880; render section frames 24000..72000, 48,000 frames) |
| Go worker tests | `go test ./... -count=1` in `services/mcp-worker` | PASS |
| Documentation | `pwsh -File tools/check-docs.ps1` | PASS |
| Generated state | `pwsh -File tools/generate-agent-state.ps1 -Headless ...` | PASS (regenerated; no drift) |
| Full desktop CTest | `ctest --preset desktop-release --output-on-failure` | **FAIL**: 6 of 64 tests failed (CTest reported 91 % passed, 661.96 s; `held-keys-desktop-workflow` skipped by its SKIP_RETURN_CODE). Passed: all phase, headless, unit, audio, contract, persistence, untiered, desktop-text-encoding, routing-workflow and phase desktop workflows. Failed outside this PR's files: `vst3-abi-workflow`, `vst3-folders-workflow`, `vst3-editor-isolation`, `production-desktop-workflow` ("Three groups do not fit in the mixer"), `history-faults` ("version history is damaged: bbe9f6f7"), `scripting` (180 s timeout). Rerunning those five failed tests individually reproduced the same failures, and `scripting` timed out again individually. None exercises the modified phase, align, signal, audio or panel paths. |

`PHASE-*` includes the new `tests/unit/phase_review.cpp`: measured-loss ordering for short and long delays, opposite
polarity, distant room and quiet microphones; fractional-delay curves against both the analytic comb and the actual
sum within 2 dB across at least 20 assessable bands; shared-summary equality with direct analysis; and progress.
`ALIGN-*` includes the new `tests/unit/align_review.cpp`: whole files at tick zero in both directions, quiet noise
floors and refused attacks with peak/limit text, trimmed continuous items, candidate preference (12 lost frames on the
next tick over 13 on the same tick), takes, cut chains, crossfades, stereo edge checks, 44.1 kHz frames and a tempo
ramp. Existing old behavior expectations changed only where the approved rules changed (algorithm version 2 and the
trimmed/whole-file Align window rules). No test was skipped, disabled or loosened.

## Realistic synthetic kit accuracy

`kj-phase-bench kit RATE` generates three microphones from one shared performance: a close microphone (direct all-piece
mix, short reflections and noise floor), an overhead microphone delayed 37 frames (bleed-weighted mix, different
reflections, noise) and an inverted room microphone delayed 271 frames (lower gain, longer reflections, higher noise).
The checked material is synthetic drums only; no synthesized guitars were used.

| Rate | Pair | Clear | Strength / clarity | Measured recorded delay | Recorded inverted | Sum dB | Assessable bands | Curve error vs offline summed band level (mean / worst) | Summary band error (mean / worst) |
| ---: | --- | --- | --- | ---: | --- | ---: | ---: | --- | --- |
| 48 kHz | close-overhead | yes | 0.81 / 0.50 | 37.00 frames | no | 0.80 | 29 | 0.48 / 2.47 dB | 0.49 / 2.59 dB |
| 48 kHz | close-room | yes | 0.76 / 0.50 | 271.00 frames | yes | 0.95 | 29 | 0.58 / 3.50 dB | 0.55 / 3.30 dB |
| 44.1 kHz | close-overhead | yes | 0.80 / 0.49 | 37.00 frames | no | -0.60 | 30 | 0.47 / 1.68 dB | 0.48 / 2.17 dB |
| 44.1 kHz | close-room | yes | 0.73 / 0.51 | 271.00 frames | yes | 0.76 | 30 | 0.80 / 4.34 dB | 0.71 / 3.59 dB |

The offline column computes the band power ratio of the actual time-domain sum against the power sum of the two
recordings over the whole signal, an independent FFT; the worst errors fall on transient band edges where a few
windows and the whole-file FFT weight non-stationary material differently. The fractional-delay test in
`phase_review.cpp` is tighter: every checked band matches the theoretical comb and actual sum within 2 dB.

## 24-track, three-minute cost

`kj-phase-bench bench RATE 180 24 CURVES MODE OUT` creates 24 mono drum microphones of three minutes each at the given
rate (8.64 M frames at 48 kHz, 7.94 M at 44.1 kHz), places them at tick zero and analyzes all 276 pairs. `whole` uses
the full range; `cut` analyzes the first 5 seconds of the same project. Every run measured 276 measurements, 8,556 band
levels, and wrote one JSON result. Baseline is the process working set with the project loaded; peak is the process peak
working set; the project recordings account for 829,440,000 bytes (48 kHz) and 762,048,000 bytes (44.1 kHz), the rest is
the analysis peak delta.

| Rate | Mode (range) | Curves | Wall | Baseline / peak working set | JSON on disk |
| ---: | --- | ---: | ---: | --- | ---: |
| 48 kHz | whole (180 s) | 0 | 1,986 ms | 845.9 / 909.7 MB | 1,045,339 bytes |
| 48 kHz | whole (180 s) | 64 | 12,753 ms | 845.9 / 909.7 MB | 1,340,548 bytes |
| 48 kHz | cut (5 s) | 0 | 601 ms | 845.9 / 909.7 MB | 1,043,988 bytes |
| 48 kHz | cut (5 s) | 64 | 930 ms | 845.9 / 909.7 MB | 1,339,168 bytes |
| 44.1 kHz | whole (180 s) | 0 | 1,852 ms | 777.5 / 836.2 MB | 1,044,498 bytes |
| 44.1 kHz | whole (180 s) | 64 | 11,994 ms | 777.5 / 836.2 MB | 1,339,519 bytes |
| 44.1 kHz | cut (5 s) | 0 | 575 ms | 777.5 / 836.2 MB | 1,043,033 bytes |
| 44.1 kHz | cut (5 s) | 64 | 842 ms | 777.5 / 836.2 MB | 1,338,159 bytes |

The summary-only run is 1.99 s / 1.85 s for all 276 pairs and all 8,556 band levels, close to the #233 prototype's
1.7 s for delay and polarity alone; the 64-curve maximum adds about 10-11 s and 0.3 MB of JSON. Most memory is the
recordings themselves; the analysis adds about 64 MB of peak working set.

## Cancellation latency

`kj-phase-bench cancel RATE 180 24 summary|curve` starts the analysis in a worker with a stop token, waits until progress
reaches 25 % (summary stage) or 85 % (curve stage) and measures the time from requesting stop until the worker returns
with `AudioCancelled`.

| Rate | Stage | Progress at stop | Latency |
| ---: | --- | ---: | ---: |
| 48 kHz | summary | 0.253 | 3.07 ms |
| 48 kHz | curves | 0.862 | 0.48 ms |
| 44.1 kHz | summary | 0.253 | 4.77 ms |
| 44.1 kHz | curves | 0.862 | 0.66 ms |

The worker checks the stop token before every window position, before each signal transform, before each batch pair
addition and before each curve window; a cancel during the heavy summary loops completes in under 5 ms on this
machine.

## Preview, panel and screenshots

`tests/desktop/PhaseFollowupVerification.cpp` verifies that the panel's Preview button is wired to the transport
audition, captures the candidate project and range, and checks that previewing an inversion or an alignment passes a
changed candidate without changing the open project or its revision. It also verifies the alignment report before the
press, both reference directions, the clear-pair only align offer, the explicit refusal for two measurements needing
different shifts, bars-and-beats range entry, summary curves for pairs without a detailed curve, UTF-8 track and
section names, section selection retention across an edit, and captures the six screenshots below. The screenshots
were taken from the isolated desktop verification with accented Italian track and section names in both themes:

- 2 microphones: [dark](screenshots/phase-2-dark.png), [light](screenshots/phase-2-light.png)
- 8 microphones: [dark](screenshots/phase-8-dark.png), [light](screenshots/phase-8-light.png)
- 24 microphones: [dark](screenshots/phase-24-dark.png), [light](screenshots/phase-24-light.png)

`verify_phase_jobs` additionally checks that revoking clients while a musician phase job is pending or completed keeps
the job and publishes its shared result with author `You`, that filling the kept-job table makes the next start throw a
`limit` error while the oldest job remains readable, and that replacing the project cancels the previous generation's
job. `phase_section_workflow.py` covers `analysis.submit` with a named section on a completed render and checks the
measured frame range 24,000..72,000 (#349).

## Not run / open boundaries

- Local Linux, WSL, `debug` and `asan-ubsan` presets: **NOT RUN** (no WSL on this machine). CI is the evidence for
  Linux GCC warnings, ASan/UBSan and TSan.
- Owner listening on real multi-microphone recordings remains open; all synthetic kit material is drums only.
- The benchmark measures analysis over in-memory recordings; disk storage of a 24-track project was not measured, and
  the disk number above is the written JSON result size. Project sample memory is reported separately in bytes.
