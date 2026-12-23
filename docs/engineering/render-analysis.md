# Revision-pinned rendering and analysis

API-004 exposes offline signal feedback through C++, Windows live IPC and the independent MCP adapter. Desktop and headless WAV export use the matching kernel for each supported profile.

## Production stereo

The default wire and headless profile remains reference mono. Use `revision-stereo` or `candidate-stereo` in the `render.submit` source field for production. The MCP adapter accepts `profile: production-stereo`. Headless `render` and `analyze` accept `--stereo`. The admitted project or candidate supplies its track instruments, mixer and master to the [shared production kernel](native-production.md).

Production jobs resolve the admitted snapshot against the immutable installed catalog. An arranged track with an unavailable instrument fails admission with a missing-device result. The historical mono profile uses the fixed compatibility instrument to render the MIDI notes in historical order, independently of assigned instruments and mixer state. [Provider lifecycle](device-providers.md#control-and-audio-lifecycle)

Production renderer identity is `native-stereo`, version 1. Each frame has two interleaved signed PCM16 samples in left, right order. A full production range includes release tails. Its end tick is the last arrangement tick and its frame count includes the extra tail frames. Explicit ranges preserve the note phase and envelope at the first requested frame. Retained jobs remain limited to 120 seconds, 60 million occurrence-frames, 8,192 sounding occurrences and 64 simultaneous voices. Under [ADR-047](../decisions/0047-windowed-render-budgets.md), explicit ranges with retained instruments or effects warm processors over a bounded pre-roll (`render_min_preroll_seconds = 2` s floor, up to `render_max_preroll_seconds = 10` s covering declared tails, compensation and active retained notes) instead of rendering from frame zero, and charge duration, occurrence and work budgets only to the active pre-roll plus requested window. Render `limit` errors name the limit, actual value and threshold (for example `limit: renderSeconds 130.0 > 120`, `limit: processorFrames ... > 60000000`). The worker uses fixed-size 256-frame stereo blocks and bounded schedule and index allocations. [Local file export](production-export.md) uses the same production blocks with independent budgets and authorization.

Render descriptions include a layout name, frame and channel sample counts and `preClampOverRangeByChannel` over the entire admitted render. Analysis returns `channelMeasurements` in left/right order with a shared relative and absolute frame range. Peak, RMS, rail counts and up to 256 waveform bins are computed per channel. There is no aggregate stereo level. The aggregate pre-clamp count is the sum of over-range left and right samples. PCM reservation uses four bytes per stereo frame under the shared 96 MiB cap. Analysis retains the same immutable stereo allocation while reading it.

## Source and signal

A committed request supplies the current session ID and expected revision. Admission checks the revision and retains its immutable project, including unsaved edits. Subsequent commits and undo cannot change that project. Earlier revisions can finish if they were already admitted. A [stored checkpoint](../specifications/08-version-control.md#live-musical-history-v1) can also supply the immutable render base with history.read. Historical candidates run in an isolated Session and retain both checkpoint and candidate IDs.

A candidate request supplies the current base revision and a canonical command batch. Admission calls the same `Session::preview` as transaction preview. The render owns the validated immutable candidate. Its separate opaque candidate ID identifies this evaluation. Provenance reports the base revision, and provisional IDs are internal to the preview. Rendering leaves project state, selection, allocator, dirty state, undo, redo, transport and device untouched. Applying a candidate requires the ordinary authorized transaction commit with the original base and operations. A stale base must be refreshed explicitly.

The optional range is `[startTick,endTick)` in project ticks at 960 ticks per quarter note. Each boundary floors its [integrated tempo-map endpoint](timing-maps.md#numerical-contract) under the admitted project or candidate. An omitted range starts at zero and ends at the last clip end. A [section name](../decisions/0052-named-sections.md) selects its ticks in the rendered project. An empty project yields a zero-frame whole render. Explicit intervals must have at least one frame and lie within the project extent. Gaps contribute silence. Notes overlapping either endpoint retain the phase and envelope offset they have in a full render. PCM16 output is mono. The floating-point renderer keeps the existing sine voices, velocity gain, short linear ramps, Nyquist filter, summation order and symmetric clamp/quantization to −32767…32767.

A render result exposes session, source kind and revision, candidate ID when applicable, reference-sine renderer version 1, requested or resolved ticks, absolute start frame, frame count, sample rate, channel count, duration and scheduled note-frames. The result uses an opaque handle independent of source identity and contains no path. Comparative clients can match range, rate, channel layout, renderer, analysis version and parameters. Same-build full/excerpt PCM equivalence is tested. A content digest is deferred. This renderer describes a reference sine signal. Live device playback has a separate reference implementation.

## Measurements

Time-domain analysis version 1 uses immutable retained PCM and the mono channel at index zero. An omitted range selects the whole render. An explicit `[startFrame,endFrame)` is relative to the render. Empty, reversed and out-of-bounds intervals fail. One frame and an end at frame count are valid. The result includes relative and absolute project frame bounds and sample count.

- Normalize nonnegative PCM16 by 32767 and negative PCM16 by 32768. Both endpoints map to unit magnitude. Peak is the largest absolute normalized sample, with the first matching frame as its location. RMS is the square root of the mean of squared normalized samples, using double accumulation. dBFS is `20 * log10(linear)`.
- Non-empty digital silence returns zero linear peak and RMS, null dBFS and peak location, and `silence: true`. Peak and RMS are sample metrics.
- `wholeRenderPreClampOverRangeSamples` counts floating mix samples strictly outside [−1,+1], over the entire render. `postClampSaturationSamples` counts retained PCM at or above +32767 or at or below −32767 in the analysis window. Rounding can bring an in-range sample to an output rail. The two counts have different provenance and can cover different intervals.
- Waveform bins are optional. Zero omits the waveform. The effective count is the smaller of the requested count and window length. Bin boundary i is `start + floor(i * length / effectiveBins)`. Bins are contiguous, ordered and non-empty, with signed linear min/max and render-relative frame bounds.

Live playback analysis is deferred. [Notes of a sample](#notes-of-a-sample) reads audio assets. Listening measures (including transients) are below.

## Listening analyzers

[ADR-040](../decisions/0040-listening-analysis.md) adds versioned analyzers over the same immutable PCM, in `modules/audio/listening.cpp`, `providers/analysis/transients.cpp` and `providers/analysis/onsets.cpp`. Generic code runs them by ID from one table; `kj-headless discover-analyzers` lists each ID, version, whether it needs a production-stereo render, and every measure with its unit. Measures are flat names `analyzer.measure` with a number, or null when undefined (the loudness of silence, a band above Nyquist, a fold-down that cancels). JSON numbers are rounded to four decimals.

| Analyzer | Measures and method | Verified with |
| --- | --- | --- |
| `loudness` 1 | ITU-R BS.1770-4 K-weighting (filter coefficients derived for any rate), 100 ms blocks. Integrated loudness gated at -70 LUFS and -10 LU; momentary (400 ms) and short-term (3 s) maxima; EBU Tech 3342 loudness range (short-term at 10 Hz, gates -70 LUFS and -20 LU, 10th to 95th percentile); true peak by 4x oversampling with a 24-tap Hann-windowed sinc per phase; sample peak, unweighted RMS, crest (peak minus RMS) and PLR (true peak minus integrated). | 1 kHz stereo sine at -23 dBFS reads -23.0 LUFS ±0.1; EBU 3341 case 3 (-36/-23/-36) ±0.1; EBU 3342 cases 1 and 2 (10 and 5 LU) ±1; quarter-rate sine at 45° reads its true crest ±0.3 dB where samples read 3 dB low. |
| `bands` 1 | Hann-windowed FFT of the largest power of two up to 100 ms (4096 at 44.1 and 48 kHz), hop of half a frame, a frame belongs to the range holding its center. Mean power of both channels in dB relative to a full-scale sine in ten bands: sub 20-60 Hz, bass 60-120, upperBass 120-250, lowMid 250-500, mid 500-1k, upperMid 1-2k, presence 2-4k, brilliance 4-8k, air 8-12k, highAir 12-20k (null above Nyquist or narrower than two bins). Power-weighted centroid from 20 Hz to 20 kHz, and tilt as the least-squares slope of band levels in dB per octave. | A 700 Hz tone at -6 dBFS reads -6 ±0.2 dB in `mid` and more than 60 dB lower in distant bands; centroid ±15 Hz. |
| `stereo` 1 | Needs `--stereo`. Correlation, mid ((L+R)/2) and side ((L-R)/2) power in dB re full-scale sine, width as side share of mid plus side power, mono loss as ungated K-weighted loudness of the stereo mix over an (L+R)/2 fold-down, and per-band correlation from the `bands` spectra (`stereo.correlation.mid` and so on). | Identical channels read correlation 1, width 0, loss 0; inverted read -1, width 1, loss null; decorrelated noise reads 0 ±0.02, width 0.5, loss 3.01 ±0.1. |
| `transients` 1 | Linked PCM16 peak detector in 5 ms windows (`peak >= 328` and `peak > 2 * envelope` with 0.9 decay per window, 25 ms minimum spacing), attributing each attack to its peak frame including partial final windows. Reports `count`, `perSecond`, `firstFrame`, and optional bounded event frames (`--events`). | Independent validation at 44.1 and 48 kHz in `tests/unit/transient_validation.cpp` (0-frame error on isolated clicks; `[0, +5 ms]` on decaying noise bursts and percussive fixtures with tempo changes and ramps). |
| `onsets` 1 | Log spectral flux: mean rise of up to 26 band levels over three quarter-frame hops of a 20 ms or longer Hann frame, above the local median by 2.5 dB, at least 40 ms apart. Works on dense and limited mixes, where `transients` finds few attacks. Reports `count`, `perSecond`, `firstFrame` and event frames. | Positions within 15 ms. Independent cases from 8 to 192 kHz in `tests/unit/transient_validation.cpp`; recall and false positives in [the validation record](../verification/listening-analysis-validation.md). |

Segments: the whole render, or with `--bars` one segment per bar from the project's meter and tempo maps (at most 512), each with ticks, render-relative frames and its 1-based bar. A partial first or last bar is kept, the effect tail beyond the range is not a bar, and the 400 ms and 3 s windows only count when they fit inside a segment. A comparison renders two projects over the same range, requires equal frame counts and reports `a`, `b` and per-measure deltas `b - a`, per segment only when both have the same bars. With `--events`, `kj-headless analyze ... --analyzers` appends `"events"` per event-capable analyzer with `total`, `truncated` (capped at 4,096 items) and `{frame, tick}` pairs converted via `TempoIndex` (accounting for tempo changes, ramps and non-zero render start frames); omitting `--events` keeps the JSON byte-identical.

Live clients find the same table under `listening` in `audio.discover` and add `analyzers all|ID,...`, then optionally `bars`, `events` and `compare renderId` or `stems trackId,...`, to `analysis.submit` with a `full` range. The compared render must belong to the same grant and have the same length, channels and rate; both stay pinned until the analysis finishes. The result keeps the time-domain fields and adds `listening`, or `comparison` with `compareRenderId`. `events` adds the same event lists as `--events` to every reported mix, comparison side and stem; analyzers with `reportsEvents` in discovery fill them, up to `maxEvents` each. MCP agents pass `analyzers`, `bars`, `events`, `compare_render_id` and `stems` to `kj_analyze_audio`.

Stems: `kj-headless analyze ... --analyzers LIST --stems TRACK[,TRACK...]` (at most 8) renders the mix's tick range once per track as a canonical candidate where only that track is soloed, so it passes through its own inserts, groups and master as in the mix. The result holds the mix, each stem's listening result and, with `bands`, `contributionDb` (stem band level minus mix band level, near 0 where the stem dominates) and `balanceDb` for every pair (a minus b). Live clients add `stems trackId,...` to `analysis.submit` (MCP: `stems` in `kj_analyze_audio`), which also requires `audio.render`: the desktop derives each soloed candidate from the project the render was made from, and the worker renders the source's tick range one stem at a time under one extra PCM reservation, then publishes `stems` in the result. Analyzers consume PCM in order through accumulators that keep only per-block and per-frame data, so a render never has to be retained to be measured; chunked and whole input give the same values. With `--stereo`, `kj-headless analyze --analyzers` streams the production render block by block, so it is bounded by the local export limit (two hours) instead of the 120-second retained cap; the mono reference render and live `analysis.submit` jobs stay retained.

Track table: `kj-headless analyze PROJECT [START END | --section NAME] --table all|TRACK[,TRACK...] [--bars-per-section BARS] [--analyzers LIST]` measures the mix, every track with material and every group in one streamed production render, so neither the 120-second render cap nor the eight-stem limit applies. A song may last up to the two-hour export limit. Sections are the project's named sections, or runs of eight bars when there are none; `--bars-per-section` always uses runs of bars. Each cell list follows `columns`: `peak` and `level` (unweighted RMS) in dBFS, `contribution` as the row's level minus the mix level, then every measure of the chosen analyzers (default `loudness` and `bands`). Rows are taken after the channel's inserts, fader and pan, and before its group or the master, and are shifted by the latency at that point so every row covers the same ticks. Contributions therefore do not add up to 0 dB when signals overlap, and a compressor on the master changes the mix row alone. Silence is `null`, so a muted track keeps an empty row. `whole` includes the effect tail after the range and sections do not. One table holds at most 64 rows besides the mix, 128 sections and 2,048 rows times sections.

Live clients submit the same table with `analysis.tracks` (MCP: `kj_analyze_tracks`), without a render job first. It requires `audio.analyze` and `audio.render`, runs on the same worker without reserving PCM, has 15 minutes to finish and publishes `table` in `analysis.result`. See [ADR-056](../decisions/0056-track-table.md).

## Admission, ownership and budgets

The desktop control thread checks exact scopes, session, revision and canonical candidate validity. The single FIFO audio worker schedules, synthesizes and measures off the message and device threads. Submission returns a queued receipt, even when work completes before the next request. Any approved client can discover the extension. Rendering requires explicit `project.read` and `audio.render`. Candidate rendering also requires `project.write`. Analysis requires `audio.analyze` and an already completed render owned by that same grant. Legacy grants remain project-only. A valid grant plus its original session is mandatory for each request. Job IDs are random, and the registry enforces owner and job kind. There is no sharing, raw PCM endpoint or remote file publication.

| Bound | Initial limit |
| --- | --- |
| Render output | Mono, 8,000–192,000 Hz, 120 s, up to 23,040,000 frames or 46,080,000 PCM bytes |
| Synthesis work | 60,000,000 intersecting scheduled note-frames or retained processor-frames over the requested range plus bounded pre-roll (2–10 s, [ADR-047](../decisions/0047-windowed-render-budgets.md)), conservatively including Nyquist-filtered voices |
| Workers and active jobs | One worker, four active jobs total including up to three waiting behind a running worker |
| Project references | Up to four active immutable sources, each bounded by the project model. Candidates use live limits of 64 commands and 8,192 new IDs |
| Retained entries | Twelve total, shared across grants, including queued jobs and terminal notices |
| PCM reservations | 96 MiB aggregate, including queued, running, retained and analysis-pinned PCM. Whole renders reserve the per-rate maximum until frame count is known |
| Worker scratch | One float buffer up to 92,160,000 bytes plus one voice list bounded by the 100,000-entity project cap |
| Analysis | One scan of at most 23,040,000 mono frames, at most 256 waveform bins |
| Lifetime | Two minutes from admission to finish, then two minutes from result publication. Expiry leaves a 30-second bounded notice |
| Framing and rate | Existing one-slot mailbox polled at 30 Hz, 70 KiB request and 2 MiB response ceilings. Lists contain at most 12 compact entries |

Duration and scheduled work are checked before allocating the sample mix. PCM reserved bytes shrink to the actual frame count on success. An admitted analysis can finish after explicit release of its source handle. Its immutable source and reservation remain pinned until the analysis finishes. Source expiry also permits already admitted analysis to finish subject to that analysis job's own deadline.

Queued cancellation discards inputs without starting work. Running cancellation is cooperative during project scanning, voice scheduling, synthesis, conversion and analysis, normally checked within 4,096 samples. Bounded buffer allocation is synchronous within the worker. Cancellation and publication share a lock. A cancellation that acquires it first prevents publication. If completion won, cancel returns completed. Release accepts terminal jobs. Expiry clears retained outputs. Revocation, grant expiry, disconnect RPC, project replacement and stopping the gateway discard results and cancel pending work. Desktop destruction joins the worker. A dropped per-request connection or cancelled MCP tool call can leave admitted work running. Normal adapter exit sends disconnect. A killed adapter is bounded by the same expiry and resource limits.

## Notes of a sample

`analysis.notes` lists the notes that one voice or instrument plays in an audio asset, as recorded and without a render ([ADR-062](../decisions/0062-sample-notes.md)). The headless form is `kj-headless asset-notes PROJECT ASSET_ID [START_FRAME END_FRAME]`. The job result holds `source` (session, revision and asset) and `notes`:

| Field | Meaning |
| --- | --- |
| `algorithm`, `version` | `sample-notes`, 1 |
| `startFrame`, `endFrame`, `sampleRateHz` | The analyzed range in the asset's own frames |
| `texture` | `single`: one clear pitch for at least half of the sounding time. `unclear`: chords, several voices, noise or percussion; no segments are listed. `silent` |
| `pitchedPercent` | Share of the sounding time with one clear pitch. Read it together with `texture`: a mix that one part dominates can pass |
| `tuningCents` | Offset that the notes share from A4 = 440 Hz |
| `segments` | Contiguous `note`, `unpitched` and `silent` parts with `startFrame` and `endFrame`. A note adds `note` (nearest MIDI number), `cents`, `frequencyHz` (median) and `confidence` (0 to 100, how periodic the sound is) |
| `total`, `truncated` | Segments found; at most 2,048 are listed |

The range is at most 300 seconds and the pitch between 40 and 2,100 Hz. Notes shorter than 60 ms are not reported. Up to 50 ms of unpitched sound right before a note, such as a consonant, belongs to it. A part is silent below -60 dBFS or 50 dB under the loudest moment of the range. See the [measured accuracy](../verification/sample-notes.md).

## Live methods

`session.hello` advertises `audioVersion: 1`. `audio.discover` reports the methods, scopes and budgets. Protocol and batch versions remain 1. Header fields below follow the [protocol framing](live-protocol.md#connection-and-framing). `candidate` appends the usual KJ-EDIT batch body. Render range metadata gives `milliBpm` at the range start, `initialMilliBpm` at project start and `variableTempo` for a map with additional points.

| Method | Fields after ticket |
| --- | --- |
| `audio.discover` | — |
| `render.submit` | `revision\|candidate baseRevision sampleRateHz full\|ticks [startTick endTick]` |
| `analysis.submit` | `renderId waveformBins full\|frames [startFrame endFrame] [analyzers all\|ID,... [bars] [events] [compare renderId\|stems trackId,...]]` |
| `analysis.tracks` | `baseRevision sampleRateHz full\|ticks\|section [startTick endTick \| "section"] barsPerSection all\|ID,... [trackId,...]` |
| `analysis.notes` | `baseRevision assetId full\|frames [startFrame endFrame]` |
| `render.list`, `analysis.list` | — |
| `render.status`, `analysis.status` | `jobId` |
| `render.describe`, `analysis.result` | `jobId` |
| `render.cancel`, `analysis.cancel` | `jobId` |
| `render.release`, `analysis.release` | `jobId` |

Status is compact. Describe/result includes provenance and measurements only when the job has completed. States are queued, running, completed, failed, cancelled and expired. Failed worker jobs carry `error.code` and `error.message`. When a render budget refuses the work, `error.details` holds `limit` (such as `noteFrames`), `actual` and `maximum` as strings, also on a refused submission. A range past the project extent is refused at submission with `invalid` and a message naming both ticks. Stale source requests return `conflict`, saturated slots return `busy`, exhausted bytes or work return `limit`, invalid windows return `invalid`, and unavailable or other-owner handles return `missing`. Frame indices, counts and job timing in microseconds use decimal strings. Counts of channels, ticks, rate and bins fit JSON integers. Queue and worker durations describe the offline job and are separate from device callback timing.

Submission uses a shared increasing request-ID sequence across render and analysis, distinct from write and transport sequences. An exact replay of the latest submission returns the same admission receipt. Changed or older IDs return `duplicate_request`. Poll the job for current status. The MCP adapter never automatically resubmits after an uncertain receipt. List retained jobs first, then inspect or release them. An expired or released job is never recreated by replay.

## MCP and headless

Use `kj_audio_discover`, `kj_render_audio`, `kj_analyze_audio`, `kj_analyze_tracks`, `kj_analyze_notes` and `kj_audio_job`. The last one accepts render/analysis and list/status/result/cancel/release. Tool schemas use snake_case, explicit range objects and the registry command schema. An older desktop produces `unsupported` for the audio capability.

Run `kj-headless analyze PROJECT [START_TICK END_TICK | --section NAME]` for full-window peak, RMS and saturation JSON at 48 kHz on a file. Add `--analyzers all|ID[,ID...]` with optional `--stereo`, `--bars` and `--compare PROJECT_B` or `--stems TRACKS` for [listening analyzers](#listening-analyzers). The synchronous C++ DSP additionally supports explicit frame windows, bins and cancellation. GUI and headless WAV commands keep their existing output contract. Live clients publish a file with `export.wav` ([ADR-051](../decisions/0051-agent-save-and-export.md)).

See [the repeatable feedback workflow](mcp.md) and [Windows verification](../verification/windows-render-analysis.md).

## Retained instruments

The immutable candidate or current revision gets independent instances through the [processor domain](processor-lifecycle.md). The domain must outlive the render, its workers and all retirements. Cancellation can remove queued owner calls and interrupt cooperative preparation. Analysis reads completed audio. Job ownership, memory reservations, permissions and publication limits remain unchanged. Close drains jobs and local export with owner service still running.

Use `onsets` to locate or count drums in a mix, and `transients` for exact positions of isolated hits. Request `transients` alone or alongside other analyzers for `transients.count`, `transients.perSecond` and `transients.firstFrame` (absolute render frame or null) over the whole render and each requested bar. See [ADR-040](../decisions/0040-listening-analysis.md) for detector limits.
