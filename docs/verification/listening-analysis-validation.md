# ANALYSIS-001 independent validation of listening analyzers

Independent reference validation of `modules/audio/listening.cpp` (`loudness`, `bands`, `stereo`) for ANALYSIS-001 ([ADR-040](../decisions/0040-listening-analysis.md)), implemented in `tests/unit/listening_validation.cpp` without reusing analyzer code from `modules/audio/listening.cpp`.

## Standards and tolerances

| Analyzer | Standard / Reference | Tolerance | Status |
| --- | --- | --- | --- |
| `loudness` 1 (K-weighting) | ITU-R BS.1770-4 Table 1 & Table 2 exact 48 kHz biquad transfer function at 100, 500, 1000, 2000, 4000, 10000 Hz | ±0.05 LU (tighter than EBU ±0.1 LU) | PASS |
| `loudness` 1 (Integrated, Momentary, Short-Term) | EBU Tech 3341 Cases 1–5 (1 kHz stereo sine at -23 and -33 dBFS; -36/-23/-36 relative gate; -72/-36/-23 absolute+relative gate; -26/-20/-26 multi-level), single-channel/mono, below-gate (-71 dBFS -> null), 0.2/0.4/1.3/3.0 s bursts; sample rates 8, 44.1, 48, 96 kHz | ±0.1 LU (EBU Tech 3341 §3.1–3.3) | PASS |
| `loudness` 1 (Loudness Range) | EBU Tech 3342 Cases 1–4 (-20/-30 -> 10 LU; -20/-15 -> 5 LU; -40/-20 -> 20 LU; -50/-35/-20/-35/-50 relative-gated -> 15 LU) and constant tone (0 LU) | ±1.0 LU (EBU Tech 3342 §4) | PASS |
| `loudness` 1 (True Peak) | ITU-R BS.1770-4 Annex 2 & EBU Tech 3341 §3.4: 1 kHz, `fs/4` at 45° and 0°, `fs/6` at 30°, `fs/8` at 22.5°, and two-sample inter-sample overshoot pulse against ideal sinc peak (`0.9 * 4 / pi`) | +0.2 / -0.4 dB (EBU Tech 3341 §3.4) | PASS |
| `bands` 1 (FFT and Parseval scaling) | Independent naive O(N²) DFT on a 4096-sample composite stereo signal (all 10 bands, `centroidHz`, `tiltDbPerOctave`) | 1e-6 dB / 1e-5 Hz | PASS |
| `bands` 1 (Analytic tones, noise, tilt) | Pure tones in all 10 named bands (40 Hz–16 kHz), analytic 60-tone band-limited noise in `mid` (560–940 Hz, -10.0 dB), analytic spectral tilts (-3.0 and +2.0 dB/oct), and 8 kHz Nyquist nulling | ±0.15 dB, ±15 Hz, ±0.15 dB/oct | PASS |
| `stereo` 1 (Closed-form cases) | Identical (`L = R`), polarity-inverted (`R = -L`), quadrature decorrelated (`cos`/`sin` at 1 kHz), hard-panned L/R, constant-power pan angles (`pi/8`, `pi/6`, `pi/3`), partial correlation (`rho = ±0.5`), and split-band stereo (`bass` +1, `upperMid` -1) | ±1e-3 correlation/width, ±0.05 dB mid/side, ±0.02 LU mono loss | PASS |
| `transients` 1 | Independent reference validation at 44.1 and 48 kHz (`tests/unit/transient_validation.cpp`): isolated mono/stereo clicks (including `-32768`), decaying noise bursts, ±327 vs ±328 threshold, spacing just below/at/above 25 ms (`rate/40`), sustained tone, 1 s linear fade-in, silence, final partial window, varied chunk sizes, 4,096-event truncation cap, and percussive fixture across tempo changes, linear ramps and non-zero render ranges | 0 frames on isolated clicks; `[0, +5 ms]` (1 analysis window) on bursts and percussive notes (`<= 16` ticks up to 150 BPM) | PASS |
| `onsets` 1 | `tests/unit/transient_validation.cpp`: clicks in one channel, both and opposite phase, steady tone, white noise, silence and chunking at 8, 44.1, 48 and 192 kHz; a synthetic mix of 16 kicks, 16 hats and a bass, clean and driven 18 dB into a limiter | ±15 ms; 32 of 32 hits in both mixes; 0 false onsets clean and at most 11 limited (the test limiter has no attack time); at most 1 false onset in 4 s of noise | PASS |

## Deviations found and fixed

Two loudness-windowing deviations were found during audit and fixed in a separate commit (`Fix incomplete trailing sub-block weighting and LRA relative gate in listening loudness`) with a dedicated regression test in `tests/unit/listening.cpp`:

1. **Incomplete trailing sub-block weighting.** `LoudnessAccumulator::finish()` normalized each 100 ms block by its actual frame count `data.frames[i]`, while `windows()` averaged all blocks equally. On renders whose length is not an exact multiple of 100 ms (the common case for musical tempos), a short trailing fragment (e.g., 2 ms) received full 100 ms weight in the final 400 ms momentary/integrated and 3.0 s short-term windows. Fixed by excluding trailing incomplete blocks (`data.frames[i] < data.block`) from 400 ms and 3.0 s loudness windows per ITU-R BS.1770-4 §2 and EBU Tech 3341, while still including all frames in peak, true-peak and RMS measurements.
2. **EBU Tech 3342 LRA relative gate boundary.** `gated()` used strict inequality (`>`) for both integrated loudness and LRA. Updated so BS.1770-4 integrated loudness keeps strict `>` while EBU Tech 3342 LRA uses `>=` per EBU Tech 3342 §3.

No defects were found in `providers/analysis/transients.cpp` during independent validation.

A manual run on the Glass Amen demo project (ticks 122880 to 180000, 48 kHz) compared detected events with the written notes, within 30 ms: `onsets` 1 found 97% of the kicks and every one of its 97 events matched a written note; `transients` 1 found 6%. Of all written notes, including soft slices that continue the previous sound, `onsets` found 49%.

## Observed edge notes

- **PCM16 asymmetric normalization floor on `R = -L`.** Per the [measurement contract](../engineering/render-analysis.md#measurements), nonnegative PCM16 samples divide by 32,767 and negative samples by 32,768. An exact integer-inverted stereo signal (`R = -L`) therefore leaves a residual mid ratio of `(0.5 / 32767.5)^2` (about -102.3 dB below the signal): `stereo.monoLossLu` correctly returns `null` (below its `1e-10` cancellation threshold), while `stereo.midDb` reports the -102.3 dB quantization residual rather than hiding legitimate -96 dB signals.
- **K-weighting across sample rates.** The bilinear derivation in `k_weighting(rate)` stays within ±0.05 LU of -23.0 LUFS on a 1 kHz stereo calibration sine across 8 kHz through 192 kHz (and within 0.007 LU at 48 kHz).
- **Non-uniform band widths on pink noise.** Because `sub` (20–60 Hz, 1.585 oct), `air` (8–12 kHz, 0.585 oct) and `highAir` (12–20 kHz, 0.737 oct) are not 1-octave bands, total band energy differs from per-octave spectral density in those outer bands; `bands.tiltDbPerOctave` is verified against its documented definition (least-squares slope of the ten band levels vs log₂ geometric band center).
- **Transient integer window and spacing rounding at 44.1 kHz.** At 44,100 Hz, `rate / 200 = 220` frames (4.989 ms) and `rate / 40 = 1,102` frames (24.989 ms, 0.5 frames below exact 25 ms). Sustained tones trigger once at onset and zero times in the steady body; slow linear fade-ins trigger zero times.

## Environment and run evidence

- Environment: Linux (Ubuntu 24.04), GCC, CMake `debug` preset (`-Wall -Wextra -Wpedantic -Wconversion -Werror`).
- Commands: `cmake --preset debug && cmake --build --preset debug && ctest --preset debug` and `pwsh -File tools/check-docs.ps1`.
- Result: PASS (`tests/unit/listening_validation.cpp`, `tests/unit/transient_validation.cpp`, `tests/unit/listening.cpp`, `tests/integration/headless.cmake`, and 11/11 CTest targets).
