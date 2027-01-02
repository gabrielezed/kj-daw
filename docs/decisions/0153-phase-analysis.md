# ADR-153 | Phase analysis, its job and the shared latest result

Status: proposed, MIX-013 (#332).

**Context.** Several microphones on one source can cancel parts of the sound when they are summed. KJ measured one pair
at a time with `relations.measure`, saved one delay and polarity, and had no view of the frequency curve, of several
pairs, or of the coverage of a range. The owner approved issue #332 on 31 December 2026.

**Decision.**

- **Measurement in `signal`.** The correlation of `compare_samples` lives in one shared accumulator
  (`sample_correlation`); `compare_samples` and the phase summary call it, so both give the same delay, polarity,
  strength and clarity for the same files, span and shift. Sum by frequency comes from averaged auto and cross spectra
  over Hann windows of `bit_ceil(rate / 8)` frames (8192 frames at 48 kHz, 5.86 Hz bins). Thirty-one third-octave bands
  report mean level and narrow minimum, coherence, and an assessable flag. Bands narrower than one bin, below the
  energy floor or under coherence 0.3 are not assessable. Curves align the windows to the measured delay before
  transforming, so a far microphone is not mistaken for unrelated sound; the "now" curve reinstates the measured delay
  phase and coherence is measured with it removed. Up to 1024 windows are averaged and the count is reported; fewer
  than 4 windows cannot assess coherence. Results use dB relative to the power sum of the two recordings.
- **Placement in `audio`.** A range in ticks is partitioned by the item boundaries of both tracks. A plain item is read
  as recorded, before item gain, take gain, faders, pan and effects; track polarity switches are applied as heard through
  `track_inverted_as_heard`, including parents. Each placement of a recording pair with a rate and a shift is one
  measurement; different takes and shifts are never averaged. Muted, stretched, pitched, reversed and offline items,
  overlapping plain items and mixed recording rates are left out with their reason. Stereo recordings are summed to mono
  and marked when their sides cancel; they are not judged. Results state revision, requested and analysed range, units,
  algorithm version and every omission. `sample_analysis_max_seconds` (ten minutes) truncates a longer range explicitly
  with a `time_limit` omission and `limited: true`.
- **Job.** `AudioJobs::submit_phase` runs the analysis on an immutable project without a render, with progress in
  permille and cooperative cancellation checked between windows and chunks. It changes nothing: revision, undo, dirty
  flag and project file stay as they were. `kj-headless analyze-phase`, the live gateway (`analysis.phase`,
  `analysis.status/result/cancel/release/list` and the shared `analysis.phase-latest`) and MCP
  (`kj_analyze_phase`, `kj_audio_job`, `kj_phase_latest`) use the same job and JSON result. Starting and reading need
  `audio.analyze` and no write permission. The result lists all pairs sorted worst first by the lowest predicted sum
  level from 20 Hz to 20 kHz over clear measurements assuming equal levels and full coherence, with unassessable pairs
  last; curves are computed only for pairs asked for.
- **Shared latest result.** The workspace holds at most one latest completed phase result with who started it and when.
  It is cleared when the project is replaced or closed, survives edits (the revision inside shows staleness), and is
  readable only with `audio.analyze` on the open project. Other clients' job status, results and lists stay private to
  their owner. `analysis.phase-latest` never exposes another client's jobs.
- **No persistent change.** Curves and grids stay in memory; nothing is added to the project format. Only delay and
  polarity are saved, and only when the musician presses Save to Relations (`relations.measure`) or a correction edit.
  Nothing is corrected automatically.

**Limits.** Analysis is of the original recordings, not after effects. Sources that move, all-pass phase rotation,
real-time meters and stretched, pitched or reversed items are out of scope. Curve values assume equal levels and full
coherence in the predicted worst level; the measured band curve uses the actual recorded spectra. A shift beyond 30 ms
from the item placement is not found, as in `relations.measure`.

**Consequences.** The project format stays at 40. A client with only `audio.analyze` can run the job and read the shared
latest result but cannot change the project. Results have bounded size: at most 64 tracks, 64 requested curves and 1024
measurements per job.

**Evidence.** `tests/unit/phase_analysis.cpp`, the headless workflow, the live and MCP conformance runs, and the desktop
verification of the panel.
