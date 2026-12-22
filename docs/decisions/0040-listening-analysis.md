# ADR-040 | Listening analysis for agents

Status: accepted by the owner on December 20, 2026 for ANALYSIS-001 ([issue #43](https://github.com/gabrielezed/kj-daw/issues/43)). Increment 1 integrated: analyzers, bar segments and A/B comparison in headless, live `analysis.submit` and MCP `kj_analyze_audio`. Increment 2 integrated: stems in headless, live and MCP, and streamed analysis of long production renders in headless.

**Context.** An agent can render a revision or a candidate and read peak, RMS, rail counts and 256 waveform bins per channel ([render and analysis](../engineering/render-analysis.md)). It cannot read loudness, frequency balance, stereo image, dynamics or how tracks overlap, so mix decisions are guesses. The [Black Voltage failure](../verification/black-voltage-listening-failure.md) showed that clean levels say nothing about whether music works; measurements will not replace listening either, but they let an agent check that a mix move did what it intended. Spec 14 already asks for algorithm IDs, versions, units, bounded results and documented tolerances.

**Decision.** Add measurements to the existing analysis job, not a new job model. A render (revision, candidate or checkpoint, mono or production stereo) is analyzed by one or more named analyzers. Each result is compact JSON with units, analyzer ID and version, the frame range and the same range in ticks and bar:beat.

- **Analyzers are registered, versioned components.** Each declares its ID, version, parameters (with bounds), result fields and units in `audio.discover`, like device providers. Generic job code runs them by ID; it never names one. They run on the audio worker, outside the real-time thread, with bounded work and cancellation.
- **Segmentation by musical time.** The caller asks for the whole range, for each bar, or for up to 64 tick ranges. Every series is indexed by ticks and bar:beat through the admitted project's tempo and meter maps, so findings map back to clips and notes. Series are capped (at most 512 segments per result); no raw spectrograms or matrices.
- **First analyzers (increment 1).**
  - `loudness` 1: ITU-R BS.1770-4 K-weighted integrated, short-term and momentary loudness in LUFS, loudness range (EBU Tech 3342), true peak by 4x oversampling in dBTP, and crest factor. Verified against the EBU Tech 3341 and 3342 test signals within their stated tolerances.
  - `bands` 1: energy in dB in ten fixed named bands (sub, bass, low-mid, mid, upper-mid, presence, brilliance and three air bands, with documented edges), spectral centroid and tilt, from a windowed FFT with documented window and hop. Verified with calibrated tones and pink noise.
  - `stereo` 1: correlation, mid and side energy and width overall and per band, and the loudness lost in a mono fold-down. Verified with in-phase, inverted and decorrelated signals.
- **Comparison.** An `ab` request analyzes two admitted renders of equal length with the same analyzers and returns per-field deltas, so an agent can check a candidate against the committed revision before it commits.
- **Stems (increment 2).** One job renders and analyzes a set of tracks or groups separately, using the production renderer with the other channels muted, and reports each stem's band contribution and per-band overlap between pairs. It reuses the candidate path rather than adding a mixer bypass.
- **Long renders (increment 2).** Analysis that streams blocks without retaining the whole PCM, so the 120-second retained cap does not limit measurement.
- **Access.** Results need `audio.analyze` as today; stems need `audio.render` too. MCP exposes analyzers through the existing `kj_analyze_audio` tool with an `analyzers` list and segmentation, and `kj-headless analyze` gains the same options. No new tool per analyzer.

**Not done.** No images, plots or spectrograms: numbers read from images are unreliable for a model and the musician has the desktop for visual inspection. No perceptual "quality" scores. No live (playback) analysis in this ADR.

**Alternatives.** A fixed set of new fields in analysis version 1 was rejected: every new measure would change generic code and the schema. Exporting WAV and analyzing outside KJ was rejected: it breaks revision pinning and needs file authority.

**Consequences.** `audio.discover` lists analyzers; analysis results gain the list of analyzers with their versions and flat measures named `analyzer.measure`, so two results compare field by field. Version-1 time-domain results stay unchanged for existing clients. Each analyzer ships with known-signal tests and a documented tolerance before it is advertised.

**Reconsider** if real-time metering for agents (live analysis) becomes a priority, or when SCRIPT-001 lets agents write their own analyzers.

## Transient estimates v1

The independent [transients accumulator](../../providers/analysis/transients.cpp) retains only attack frames across chunks. In each 5 ms window the linked PCM16 peak must reach 328 and exceed twice the prior envelope (0.9 decay per window), with 25 ms minimum spacing. Attribute to the peak frame, including a partial final window. Count, attacks per second and first frame are bounded summaries per range. Sustained and slowly rising sounds are intentionally skipped. Under a limiter that holds peaks near the ceiling a new attack rarely doubles the envelope, so the count can approach zero on a mix full of drums, and the separate `onsets` analyzer covers that material by spectral change ([#119](https://github.com/gabrielezed/kj-daw/issues/119)); the discovery description says so and `tests/unit/transient_validation.cpp` documents it.

The analyzer contract includes an optional generic `events` callback returning event frames from render start, capped at 4,096 events per analyzer with `total` and `truncated`. Analyzers without events stay unchanged. `kj-headless analyze ... --analyzers ... --events` prints each event's render frame and project tick converted through `TempoIndex` (accounting for tempo changes, ramps and non-zero render start frames); omitting `--events` keeps the output byte-identical. Independent validation at 44.1 and 48 kHz lives in `tests/unit/transient_validation.cpp` and [the validation record](../verification/listening-analysis-validation.md). Exposing event lists over live IPC and MCP remains a separate follow-up.
