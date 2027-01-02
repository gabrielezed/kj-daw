# ADR-153 | Phase analysis, its job and the shared latest result

Status: proposed, MIX-013 (#332).

**Context.** Several microphones on one source can cancel parts of the sound when they are summed. KJ measured one pair
at a time with `relations.measure`, saved one delay and polarity, and had no view of the frequency curve, of several
pairs, or of the coverage of a range. The owner approved issue #332 on 31 December 2026. Review found that delay alone
does not say how much sound is lost, that summary spectra were transformed once per pair and that progress did not
move during most of the work.

**Decision.**

- **Measurement in `signal`.** The correlation of `compare_samples` lives in one shared accumulator
  (`sample_correlation`); `compare_samples` and the phase summary call it, so both give the same delay, polarity,
  strength and clarity for the same files, span and shift. Sum by frequency comes from averaged auto and cross spectra
  over Hann windows of `bit_ceil(rate / 8)` frames (8192 frames at 48 kHz, 5.86 Hz bins). Thirty-one third-octave bands
  report mean level and narrow minimum, coherence, and an assessable flag. Bands narrower than one bin, below the
  energy floor or under coherence 0.3 are not assessable. Curves align the windows to the measured delay before
  transforming, so a far microphone is not mistaken for unrelated sound; the "now" curve reinstates the measured delay
  phase and coherence is measured with it removed. Up to 1024 windows are averaged and the count is reported; fewer
  than 4 windows cannot assess coherence. Levels are dB relative to the power sum of the two recordings and state
  whether the signal is inverted, including the track polarity switches as heard.
- **Measured loss, every measurement.** Version 2 computes the 31 `PhaseBandLevel` values for every measurement, not
  only for requested curves. `sumDb` is the energy-weighted mean level of A+B over the assessable bands relative to the
  power sum at the recorded levels: lower means more cancellation. `worstDb` of a pair is the lowest `sumDb` over its
  clear measurements; a measurement without a clear sum has no level. Pairs are ordered worst first by that measured
  `worstDb`, unassessable last. A clear pair needs correction when its heard polarity is opposite or its measured sum
  level is at most `phase_loss_threshold_db` (-1 dB); a non-zero delay with a good sum is reported but not marked as a
  loss. The JSON result carries `sumDb` and `bands` for every measurement and states the ordering formula.
- **Shared work and progress.** Multi-interval plans are transformed once per distinct window position and interval
  clip, and those spectra feed every pair using that window. Bands and correlation come from the same accumulated
  spectra, so a shared summary matches a direct one. Progress advances for every window position of the summaries and
  every window of each requested curve; cancellation is checked before each window and each signal transform.
- **Placement in `audio`.** A range in ticks is partitioned by the item boundaries of both tracks. A plain item is read
  as recorded, before item gain, take gain, faders, pan and effects; track polarity switches are applied as heard through
  `track_inverted_as_heard`, including parents. Each placement of a recording pair with a rate and a shift is one
  measurement; different takes and shifts are never averaged. Muted, stretched, pitched, reversed and offline items,
  overlapping plain items and mixed recording rates are left out with their reason. Stereo recordings are summed to
  mono and marked when their sides cancel; they are not judged. Results state revision, requested and analysed range,
  units, algorithm version and every omission. `sample_analysis_max_seconds` (ten minutes) truncates a longer range
  explicitly with a `time_limit` omission and `limited: true`.
- **Job and lifecycle.** `AudioJobs::submit_phase` runs the analysis on an immutable project without a render, with
  progress in permille and cooperative cancellation. It changes nothing: revision, undo, dirty flag and project file
  stay as they were. `kj-headless analyze-phase`, the live gateway (`analysis.phase`,
  `analysis.status/result/cancel/release/list` and the shared `analysis.phase-latest`) and MCP
  (`kj_analyze_phase`, `kj_audio_job`, `kj_phase_latest`) use the same job and JSON result. Starting and reading need
  `audio.analyze` and no write permission. Curves are computed only for pairs asked for. A full phase job table refuses
  with a limit error instead of dropping the oldest job. Revoking live clients cancels their jobs only; the musician's
  panel job keeps running and publishes its result. Replacing the project cancels jobs of the previous generation.
  A live analysis of a named render section copies the render description before reading its range.
- **Shared latest result.** The workspace holds at most one latest completed phase result with who started it and when.
  It is cleared when the project is replaced or closed, survives edits (the revision inside shows staleness), and is
  readable only with `audio.analyze` on the open project. Other clients' job status, results and lists stay private to
  their owner. `analysis.phase-latest` never exposes another client's jobs.
- **No persistent change.** Curves and grids stay in memory; nothing is added to the project format. Only delay and
  polarity are saved, and only when the musician presses Save to Relations (`relations.measure`) or a correction edit.
  Nothing is corrected automatically. Panel suggestions, the ambiguous multi-measurement refusal and the preview are
  part of ADR-154 and the desktop contract.

**Limits.** Analysis is of the original recordings, not after effects. Sources that move, all-pass phase rotation,
real-time meters and stretched, pitched or reversed items are out of scope. A shift beyond 30 ms from the item placement
is not found, as in `relations.measure`. Summary levels are measured at the stored recording levels; item and take
gain, faders and effects are not part of the analysis. Results have bounded size: at most 64 tracks, 64 requested curves
and 1024 measurements per job; the 31 band levels of every measurement are always included in the bounded JSON result.

**Performance and cancellation (measured evidence).** On the review machine (AMD Ryzen 7 5800X, Windows 11 x64, MSVC
19.44, Release), a synthetic 24-track drum kit with close, overhead and room microphones, reflections, bleed and noise,
3 minutes per track, 276 pairs, took 1.99 s at 48 kHz and 1.85 s at 44.1 kHz for all measured summaries and bands; with
64 curves requested it took 12.75 s and 11.99 s. A 5 s cut of the same project took 0.60 s / 0.93 s (48 kHz, 0/64
curves) and 0.58 s / 0.84 s (44.1 kHz). Peak working set was 910 MB at 48 kHz and 836 MB at 44.1 kHz, including 829 MB
and 762 MB of recording samples in memory; the analysis added about 64 MB. The JSON result was 1.05 MB without curves
and 1.34 MB with 64 curves. Cancelling during the summary stage took 3.1 ms at 48 kHz and 4.8 ms at 44.1 kHz, and
during the curve stage 0.5 ms and 0.7 ms. The realistic 3-track kit recovered the injected delays 37 and 271 frames
exactly at both rates, detected the inverted room microphone, and its curves matched the offline summed band levels
within a mean of 0.5-0.8 dB (worst band 4.4 dB on transient edges). The fractional-delay test compares curves with the
theoretical comb and the actual sum within 2 dB. Full commands and measurements are in
[the review verification record](../verification/phase-analysis-review.md).

**Consequences.** The project format stays at 40. A client with only `audio.analyze` can run the job and read the shared
latest result but cannot change the project. The result is larger than version 1 because every measurement carries its
31 band levels, but remains bounded and is still one shared latest result in memory.

**Evidence.** `tests/unit/phase_analysis.cpp`, `tests/unit/phase_review.cpp`, the headless workflow, the live and MCP
conformance runs (including the section analysis in `tests/mcp/phase_section_workflow.py`), `kj-phase-bench`, and the
desktop verification of the panel in `tests/desktop/PhaseFollowupVerification.cpp`.
