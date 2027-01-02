# ADR-156 | Mono fold-down, loudness targets and seamless loops in shared export

Status: proposed; mono fold-down and loudness/peak targets implemented in step 2 stage 2, loop export in stage 3. Extends [ADR-061](0061-render-options.md), [ADR-074](0074-separate-track-files.md) and
[ADR-111](0111-audio-export-formats.md); uses the loudness and true-peak definitions of
[ADR-040](0040-listening-analysis.md). Part of #338 step 2.

## Context

Game assets and other downstream systems often need mono files, a predictable loudness with a true-peak
ceiling, and a loop that wraps its own effect tails. KJ export already has a shared `WaveExportOptions` and
`export_wave` path for WAV, FLAC, OGG and MP3, but it always produces stereo production files, can only measure
loudness rather than aim at a level, and leaves loop construction to a three-pass example in the guide. The
desktop Render window, live `export.wav` and headless `render` need the same contract, and old requests must
keep producing byte-identical files.

## Decision

- **One shared contract.** Add the new choices to `WaveExportOptions`:
  `bool mono` (production fold-down to one channel), `std::optional<double> target_lufs` (integrated BS.1770
  loudness target), `std::optional<double> target_peak` (sample-peak target in dBFS),
  `std::optional<double> true_peak_ceiling` (dBTP ceiling), and in the loop stage the loop range description.
  The headless CLI, `RenderPanel`, live `export.wav` and `export_wave` fill the same value. Missing fields keep
  their default values and follow the existing single-pass code path so old requests remain byte-identical.
- **Mono is a production fold-down, not the reference sine.** `render --mono` requests a one-channel production
  mix; `--stereo` stays stereo; neither keeps the historical mono reference sine. `--mono` and `--stereo` are
  mutually exclusive. The fold rule is `mono = (left + right) / 2` per frame, the same level rule the stereo
  analyzer reports as mono fold-down loss. It is linear: a centered equal-level source keeps its level, a
  fully out-of-phase stereo source cancels, and no extra gain or limiter is added. Target measurement uses the
  actual channel count of the file (one channel for mono, two for stereo).
- **Targets are static linear gain with an explicit true-peak ceiling.** At most one of `--lufs LUFS` and
  `--peak DBFS` is a target; `--true-peak DBTP` sets the ceiling (defaulting to `-1.0 dBTP` when a target is
  given and no ceiling is named; a ceiling alone only attenuates if needed). The measurement pass uses the same
  range, tail, trim threshold, fold-down and channel count as the output and measures the unclamped float
  signal for true peak, integrated loudness and sample peak. The applied gain is
  `target - source_measurement` (for LUFS or sample peak) reduced if necessary so that
  `source_true_peak + gain <= ceiling`. A target that would require more gain than the ceiling allows is capped
  and reported as capped; a silent render, or a loudness target on a render too short or quiet for a defined
  integrated loudness, is refused with `invalid` instead of writing a misleading file. Gain is applied before
  dither, quantization and encoding; the ceiling prevents integer clipping. No limiter or dynamics processing is
  added, so the waveform shape is preserved. The result reports applied gain, actual loudness/true peak and the
  capped state in addition to the existing measurements.
- **Targets and collections.** Loudness, peak and ceiling options apply to one mix export. `--tracks` and
  `--versions` refuse them with `invalid` before writing any file: the files are independent stems or versions,
  they omit the master chain, and a shared gain would not define one target for all of them. `--mono` stays a
  single-mix choice too; layered/version folder exports remain stereo. Tests cover the refusal and absence of
  partial files.
- **Loop export belongs in the same contract.** The loop stage adds `--loop` for a named section or explicit
  range in a production WAV (stereo or mono): the output has exactly the range's frames, no trimming or tail
  extension, and the range is rendered as a periodic steady state so the end leads into the start with tails
  included. The signal is rendered from a cyclic frame position inside the loop range with warm-up long enough
  for the prepared effects' declared tails, then one loop pass is written; this is compared with the steady
  manual repeated-pass render. WAV writes a `smpl` chunk with loop start `0` and inclusive end
  `frames - 1`; unsupported formats refuse `--loop`. The report gives loop frames, boundary step, the difference
  between the first and following pass, and a warning when free-running modulation or a non-periodic processor
  keeps passes from matching. Events whose start lies in the range repeat: long MIDI clips contribute only their
  notes in that window, pattern placements are expanded into clips, and an audio item crossing the range start
  is reported in the warnings. Free-running modulation is found by comparing the following pass instead of naming
  concrete devices in generic code. The guide's three-pass script is simplified to use `render --loop`.
- **Surfaces and compatibility.** `render` accepts `--mono`, `--lufs`, `--peak`, `--true-peak` and `--loop`
  with the same validation as the shared API; `RenderPanel` exposes channel mode and target controls and stores
  them as delivery settings; live `export.wav` adds optional words at the end of its existing record and MCP
  uses the same method. Reports and protocol fields are additive and only emitted for requests that use the new
  options. Existing tests keep the old byte hashes and round-trip measurements.

## Alternatives

- **Mono as `(L + R) / sqrt(2)` or only the left channel.** Constant-power scaling raises a centered source by
  3 dB and can clip; taking one channel discards the other. `(L + R) / 2` matches the existing stereo
  mono-loss measurement and never increases the peak of an in-phase pair.
- **A limiter to always reach the loudness target.** A dynamics process changes peaks and timbre, and the
  generic export path cannot name a concrete native effect. Static gain with a reported ceiling is predictable
  and keeps the mix intact; users who want a limited master can insert the limiter in the project.
- **Per-track normalization or one shared gain on `--tracks`.** Per-track targets destroy the balance between
  stems; a shared gain cannot represent the missing master chain and still promise a target. Refusal is simpler
  and testable; revisit if the owner needs normalized stems.
- **Looping by repeating the whole arrangement.** The caller would still have to know how many passes and how
  the pre-roll cap interacts with long tails. A cyclic render keeps one loop-length output and handles tails
  inside the renderer.
- **New separate command names.** Keeping the options in `render`/`export_wave` gives CLI, desktop and live one
  contract and one verification path.

## Consequences

- Target export renders the mix twice when a target or ceiling is used (measurement then writing), so its time
  is about twice a plain export; plain exports stay single-pass and byte-identical. Cancellation is checked in
  both passes and nothing is published until the second pass seals.
- Loop rendering adds warm-up work proportional to the declared effect tails and renders the following pass for
  comparison (two passes, or one measurement pass plus two written passes with a target); long loops or many
  passes can hit the existing render time and work limits, reported with the same limit errors. A range whose
  tick length is not a whole number of frames reports the shorter or longer following pass in `loopWarnings`.
- Output loudness is measured before lossy encoding, as all existing measurements are; OGG/MP3 decoders can
  differ slightly.
- The desktop Render window grows two compact controls (channel and target) without changing existing defaults
  or stored settings.
- Tests and the guide must cover dry, short, silent, loud and out-of-phase mono/target cases, and loops on
  main, reverb, synced delay, sidechain, rates and tempos, plus independent meter comparison where available.
