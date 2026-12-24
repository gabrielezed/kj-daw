# Wave Synth

**Status: INST-003, implemented** (section 14). The owner accepted the patches on December 24, 2026; review of the panel is open. Owner direction of December 22, 2026: a general-purpose polyphonic synthesizer, not an emulation, with three oscillators, at least 16 notes, custom waveforms and an extremely CPU-efficient implementation.

Working identity: type `kj.wave-synth`, name "Wave Synth". The name can change at any time. The type ID is saved in projects, so it is fixed when package G1 merges. Poly Synth (`kj.poly-synth`) stays unchanged and existing projects keep their sound.

Read with the [provider contract](../engineering/device-providers.md), [processor lifecycle](../engineering/processor-lifecycle.md), [audio engine](09-audio-engine.md) and [parameter semantics](../decisions/0039-device-parameter-semantics.md). Host behavior below was read from `main` at bff89f5.

## 1. Scope

| Included | Left out of version 1 |
| --- | --- |
| Three oscillators: sine, triangle, saw, pulse with width, and user waves | Importing wavetable files, granular and spectral synthesis |
| Up to 8 user waves, drawn or described by harmonics, with morphing between them | Hard sync (needs band-limited reset of arbitrary waves) |
| Unison up to 8 per oscillator, sub oscillator, noise | Analog circuit modelling |
| Phase modulation between oscillators | Built-in effects: use KJ inserts |
| One multimode filter per voice, with drive | Second filter, filter FM, arpeggiator |
| 3 envelopes, 2 LFOs, 8-slot modulation matrix | Unmapped MIDI CCs and polyphonic aftertouch |
| Pitch bend (`bend-range`), sustain pedal (CC 64), volume (CC 7), expression (CC 11), mod wheel (CC 1) and channel pressure | MPE and microtuning |
| Poly, mono and legato, glide, 1 to 32 voices (default 16) | |

## 2. Why a retained processor

Prepared notes, used by Poly Synth and the Sampler, must rebuild sound at any offset with no history and at most 64 bytes per note. Filters, glide, mono mode, voice limits and shared LFOs all need history. Wave Synth therefore implements `RetainedProcessor` ([ADR-021](../decisions/0021-retained-processors.md)): one instance per track, called with a stereo span and sorted events.

Consequences to design for:

- **Seek starts empty.** After a discontinuity the host calls `reset()`. A note already held at that position does not sound.
- **Excerpts use pre-roll.** Renders of a late range warm the processor up for 2 to 10 seconds. State older than that is not reproduced.
- **Rendering is serial.** `mix_stereo` runs every track on one thread, so synth CPU adds up across tracks.

## 3. Host gaps

These limits are in the host, not in the synth. Without H2, H3 and H4 the instrument would work but feel broken. All are resolved: H3, H5 and H6 by [ADR-065](../decisions/0065-instruments-edited-in-place.md), H4 by [ADR-058](../decisions/0058-instrument-automation-and-midi-controls.md) and [ADR-066](../decisions/0066-instrument-automation-points.md). The table keeps the findings.

| ID | Finding | Evidence | Required change |
| --- | --- | --- | --- |
| H1 | Nothing disables subnormal floats. A decaying filter gets about 25 to 55 times slower on them (section 11). | No flush-to-zero code in the repository | Scoped guard around `mix_stereo_impl`, which serves live, audition, render and benchmark. Set FTZ and DAZ, restore the previous state on exit. |
| H2 | Knobs are linear and descriptors carry no curve, so a 20 Hz to 20 kHz knob spends half its travel above 10 kHz. Automation is normalized, with no declared mapping to physical units. | `add_field` in `modules/ui/inspector/InstrumentEditor.hpp`, `ParameterDescriptor` | Descriptor field `scale` (linear, logarithmic, quadratic), used by the knob, by automation and by discovery. Implemented by [ADR-053](../decisions/0053-device-parameters-in-real-units.md). |
| H3 | Any note edit during playback replaces the schedule and resets every retained processor, so all sounding notes stop. Native processors are also rebuilt, because reuse requires `isolated_processing`. Any parameter edit rebuilds the instrument. | `DeviceHosting::observe` and `prepare`, `render_block` in `modules/ui/transport/Transport.hpp` | Reuse native processors, deliver parameter-only commits, undo and redo to the running instance, and keep voices across a schedule replacement (section 9). |
| H4 | Instrument parameters cannot be automated. Insert automation is applied once per host block, looks the parameter up by name in the callback, and depends on how the block is split. | `automation_range` in `modules/project/project.cpp`, `mix_stereo_impl` | [#80](https://github.com/gabrielezed/kj-daw/issues/80), instrument part (section 9). |
| H5 | At most 16 tracks can use a retained instrument, VST3 included. The owner's December 21 composition had 21 tracks. | `prepare_processor` in `modules/audio/processor_track.hpp` | Raise the limit to 64 after checking the 128-slot processor domain during schedule replacement. |
| H6 | Turning a knob of a native instrument is silent until release. | `onDragEnd` commit in the same editor | Transient delivery during the drag, one commit on release. |

A project also allows 64 simultaneous notes in total, held notes and prepared-note tails together. This is a rejection, not voice stealing, and version 1 keeps it. The synth's own release tails do not count.

## 4. Signal path

```text
          pitch, glide, modulation
                    |
 OSC 3 --+--PM--> OSC 2 --+--PM--> OSC 1       (3 to 1 is also available)
   |     |          |                |
 level, pan, unison spread per oscillator
   +----------------+----------------+-- SUB -- NOISE
                    |
          drive -> filter (stereo)             SUB can bypass the filter
                    |
          amplitude envelope x velocity
                    |
             sum of voices -> output level -> track inserts
```

Render order in a voice is 3, 2, 1, because a modulator must exist before its carrier. A phase modulation source is the oscillator's mono unison sum, normalized by the unison gain and taken **before** its level. Level zero therefore still allows modulation.

## 5. Parameters

IDs are stable and lowercase. `oscN` stands for `osc1` to `osc3`, `lfoN` for `lfo1` and `lfo2`, `modN` for `mod1` to `mod8`. Every parameter needs a description, a group and, where listed, an `active_when` condition. Continuous parameters are automatable except where marked with †. Booleans, integers and choices are not automatable.

| Group | ID | Range, default | Scale and notes |
| --- | --- | --- | --- |
| Osc 1–3 | `oscN-on` | boolean, on for 1 only | An oscillator that is off costs nothing |
| | `oscN-wave` | Sine, Triangle, Saw, Pulse, User; Saw | |
| | `oscN-width` | 1–99 %, 50 | Active for Pulse |
| | `oscN-position` | 0–100 %, 0 | Active for User. Morphs across the user waves in use |
| | `oscN-coarse` | −48 to 48 st, 0 | Integer |
| | `oscN-fine` | −100 to 100 ct, 0 | |
| | `oscN-level` | 0–100 %, 80 | Quadratic |
| | `oscN-pan` | −100 to 100, 0 | Constant power |
| | `oscN-unison` | 1–8, 1 | Integer. 1 to 4 cost one SIMD group, 5 to 8 cost two |
| | `oscN-detune` | 0–100 ct, 12 | Quadratic. Distance between the outer copies |
| | `oscN-spread` | 0–100 %, 50 | Stereo width of the copies |
| | `oscN-phase` | 0–360°, 0 | Start phase |
| | `oscN-free` | boolean, off | Seeded random start phase per copy |
| Phase mod | `pm-3-2`, `pm-3-1`, `pm-2-1` | 0–100 %, 0 | Quadratic, up to 2 cycles peak |
| Sub, noise | `sub-level`, `noise-level` | 0–100 %, 0 | Quadratic |
| | `sub-wave` | Sine, Square; Sine | |
| | `sub-octave` | −1, −2; −1 | |
| | `sub-direct` | boolean, off | Bypasses the filter |
| | `noise-color` | 0–100 %, 0 | White to dark, one pole |
| Filter | `filter-type` | Off, Low 12, Low 24, Band 12, High 12, Notch; Low 12 | |
| | `filter-cutoff` | 20–20,000 Hz, 20,000 | Logarithmic, limited to 45 % of the rate |
| | `filter-resonance` | 0–100 %, 10 | Q from 0.5 to 20, logarithmic. No self-oscillation |
| | `filter-drive` | 0–24 dB, 0 | 0 bypasses the shaper |
| | `filter-key` | 0–100 %, 0 | Key tracking around C4 |
| | `filter-envelope` | −96 to 96 st, 0 | Amount of envelope 2 |
| Amp, Env 2, Env 3 | `amp-`, `env2-`, `env3-` with `attack`, `decay` | 0–10,000 ms, 2 and 300 | Quadratic |
| | same, `sustain` | 0–100 %, 80 | |
| | same, `release` † | 0–10,000 ms, 200 | Quadratic. `amp-release` sets the reported tail |
| | `amp-velocity` | 0–100 %, 60 | |
| LFO 1–2 | `lfoN-wave` | Sine, Triangle, Ramp up, Ramp down, Square, Random; Sine | |
| | `lfoN-sync` | boolean, off | |
| | `lfoN-rate` | 0.01–40 Hz, 2 | Logarithmic. Active when not synced |
| | `lfoN-division` | 4 bars to 1/32, with triplets and dots; 1/4 | Active when synced |
| | `lfoN-scope` | Per note, Shared; Per note | |
| | `lfoN-phase`, `lfoN-fade` | 0–360°, 0; 0–5,000 ms, 0 | Fade applies per note |
| Matrix | `modN-source` | Off, Env 2, Env 3, LFO 1, LFO 2, Velocity, Key, Random, Mod Wheel, Pressure; Off | |
| | `modN-target` | see below; Filter cutoff | |
| | `modN-amount` | −100 to 100 %, 0 | |
| Voice | `play-mode` | Poly, Mono, Legato; Poly | |
| | `voices` | 1–32, 16 | Integer. Active for Poly |
| | `glide` | 0–2,000 ms, 0 | Quadratic. Mono glides on every note, Legato on overlapping notes only |
| | `tune` | −100 to 100 ct, 0 | |
| | `level` | −60 to 12 dB, −12 | −60 is silence |
| | `bend-range` | 0–48 st, 2 | Integer. Direct pitch bend range applied to every sounding voice |

That is 111 parameters, inside the limit of 512. Discovery text costs an estimated 60 KiB of the 1,536 KiB that a live discovery reply spends on devices; G1 records the measured cost.

Matrix targets and their depth at 100 %: all pitch, pitch of oscillator 1, 2 or 3 (±24 st); level of oscillator 1, 2 or 3 (±100 %); shape of oscillator 1, 2 or 3, meaning width or position (±100 % of range); detune of all (±100 %); each phase modulation amount (±100 %); cutoff (±60 st); resonance (±100 %); pan (±100 %); amplitude (±100 %); rate of LFO 1 or 2 (±4 octaves). Several slots may share a target and add up. The sum is clamped to the target's range.

## 6. DSP

### 6.1 Oscillators

**One engine for every waveform: band-limited tables with linear interpolation.** In the prototype this was both cheaper and much cleaner than PolyBLEP (section 11), and user waves need tables anyway.

- **Phase** is an unsigned 32-bit accumulator that wraps for free. The top bits index the table and the rest are the fraction. Never keep phase as a growing float.
- **Table levels.** Two per octave, 24 levels, starting at 20 Hz. A level keeps `floor(edge / top)` harmonics, where `top` is its highest fundamental and `edge` is 28 kHz at a 48 kHz rate. Content between 24 and 28 kHz folds to 20 kHz or above. In general `edge = min(28 kHz, max(rate / 2, rate − 20 kHz))`. Levels are therefore built per sample rate.
- **Table length** follows the harmonic count: 4,096 above 160 harmonics, 2,048 above 40, otherwise 1,024. Add one guard sample. A factory wave is 196 KiB, so only the touched level reaches the cache.
- **Level choice** uses the highest instantaneous frequency in the oscillator: detuned copies, pitch modulation and, for phase modulation, `f_carrier + 2π × index × f_modulator`. When the level changes, render one control tick with both levels and crossfade.
- **Pulse** is the difference of two saw reads offset by the width, which removes DC and allows smooth width modulation. **User morph** blends two adjacent waves. Both are the same two-tap kernel.
- **Unison** copies are SIMD lanes sharing one table level. Total gain is `1 / sqrt(count)`. Round the lane count up to 4 or 8 and give unused lanes zero gain. Copies are spaced evenly in pitch from `−detune / 2` to `+detune / 2` and evenly in stereo within the spread. Pan 0 gives each side `1 / sqrt(2)`.
- **Phase modulation** is added to the phase before the read. It can still alias at a high index. Measure and document it. Oversampling is not part of version 1.
- **Noise and sub** are mono and centred (`1 / sqrt(2)` per side).
- **Velocity** (`amp-velocity` = `s`) scales voice amplitude by `1 − s + s × velocity / 127`.

### 6.2 Filter

Use the trapezoidal state-variable form that computes `a1, a2, a3` from `g = tan(π fc / rate)` and `k = 1 / Q` ([known implementation](https://gist.github.com/hollance/2891d89c57adc71d9560bcf0e1e55c4b)). It stays stable under fast cutoff changes and gives every response from the same two states.

- Compute coefficients once per control tick and interpolate `a1`, `a2`, `a3` and the output mix linearly between ticks.
- Low 24 is two stages in series. Stage one uses a fixed Q of 0.54, stage two carries the resonance. Band-pass has unity gain at its peak (`k × v1`). Key tracking around C4 and the filter envelope add in semitones.
- Drive is `x (27 + x²) / (27 + 9x²)` with `x` limited to ±3, before the filter. Skip the stage at 0 dB.
- Single precision is enough: against double precision the error was −81 dB at 20 Hz cutoff and −98 dB at 100 Hz, both at Q 10 and 48 kHz.
- When all of a voice's lanes have equal left and right gain, filter one channel instead of two.

### 6.3 Envelopes, LFOs and randomness

- Envelopes are exponential and evaluated in closed form at tick ends, with linear interpolation between them. A 0 ms segment lasts 16 frames, which avoids a click. Release starts from the current value and ends at exactly zero after the set time.
- A per-note LFO starts at note-on. A shared LFO derives its phase from the absolute frame, or from the tick when synced, so a seek lands on the right phase. Modulating a shared LFO's rate makes it depend on history, which is accepted.
- Random values come from a small integer generator seeded by the note's **absolute start frame and pitch**. Do not seed from `ProcessorEvent::occurrence`: the host renumbers it when the render range or arrangement changes.

## 7. Real-time execution

### 7.1 Control tick

The control tick is **16 frames, aligned to the absolute `ProcessorContext::frame`**, not to the start of the call. Quanta of 8, 16, 32 and 64 frames cost the same in the prototype, so the short tick gives better modulation for free.

`process()` splits its span at tick boundaries and at event offsets. Ramps live in voice state as a value and a step, so a tick interrupted by the end of a host block resumes exactly. **Output must be bit-identical for every way of splitting the same frames into calls**, on one build and machine. This keeps live playback equal to export when the device block is 441 or 480 frames.

### 7.2 Work per segment

```text
process():
  take pending parameter changes
  no active voice and no event -> zero both spans, return
  for each segment between ticks and events:
      apply events at its first frame
      on a tick: control pass for all active voices
      for each group of 4 active voices:
          render each voice's oscillators to its own 16-frame stereo buffer
          interleave, drive, filter, amplitude ramp, add to output
      retire finished voices
```

- **Layouts differ on purpose.** Oscillators compute four consecutive samples of one copy at a time and add all copies before they store, which keeps the operations and the bits of the scalar version for any unison count. Filters use SIMD across the channels of two voices, because a recursive filter cannot be vectorized over time.
- **Dense active list.** Store hot state as arrays by field in aligned groups of four voices. Keep note number, token and allocation data in a separate cold array. Loop over active voices, never over capacity.
- **Compile the patch.** When a parameter changes, build a small plan: enabled oscillators, kernel per oscillator (one or two taps, with or without phase modulation), filter variant, and only the matrix routes with a source and a non-zero amount. Inner loops contain no parameter branches.
- **Choose kernels by function pointer or switch once per segment and voice**, from a fixed set of template instances. Do not multiply variants without a measured gain.
- **Math functions belong in the control pass.** `exp2` and `tan` cost 2 to 4 ns each there, about 0.06 % of real time for 16 voices. Do not write approximations until a profile shows they matter. None may appear per sample.

### 7.3 Instruction sets

Version 1 ships **one SSE2 implementation**, the x64 baseline on both compilers, in `kernels_sse2.hpp`, selected in `kernels_select.hpp`, so a NEON version can follow for macOS. Other processors run the scalar kernels. Read each pair of adjacent samples with one 64-bit load, not with gather.

AVX2 saved about 25 % in the oscillator kernel alone, and gather varied by a factor of two between compilers. Add an AVX2 path only if it saves at least 25 % of the **whole** heavy patch (B3). If it is added: detect it once in `activate()`, put it in its own source file with internal linkage only, and include no shared inline code there, or the linker may select an AVX2 copy of a common function and crash older machines.

Keep strict floating-point semantics. Do not use fast-math options, and do not let a compiler contract to FMA in only one build.

### 7.4 Real-time rules

- `process()` and `reset()` never allocate, lock, log, throw, build tables or release the last owner of a resource.
- Capacity is fixed: 32 voices plus 8 spare slots for fading stolen voices, all in one aligned block allocated before activation.
- A block with 16 new notes costs at most twice the steady block. Note-on does table selection and state setup only.
- A released voice ends when its envelope does. A voice whose sustain is zero ends after its decay.
- `reset()` clears voices immediately. `clear()` clears all history. Both cost the same regardless of the patch.

## 8. Voices

| Case | Rule |
| --- | --- |
| Note-on, slot free | Take the lowest free slot |
| Limit reached | Steal in this order: quietest released voice, then oldest held voice. The stolen voice fades over 64 frames in a spare slot while the new one starts |
| No spare slot | Reuse the spare that is closest to silence |
| Same pitch twice | Two independent voices, paired by occurrence token |
| Note-off without a voice | Ignore. This is normal after `reset()` |
| Mono | One voice, last-note priority. Releasing a key returns to the most recent held note. Envelopes restart from their current value |
| Legato | As Mono, but overlapping notes keep envelopes and phase |
| Lower `voices` or change mode while playing | Fade the excess voices over 64 frames |

At the same frame, note-offs arrive before note-ons.

## 9. Parameter changes and automation

**Storage.** One atomic value per continuous parameter plus an atomic dirty mask. Writers store the value, then set the bit with release order. The audio thread does one relaxed load per block, and exchanges the mask only when it is not zero. Two threads can write: the message thread and the automation path in the callback.

**Smoothing.** Continuous targets ramp over one tick. Level, cutoff and pan changes that arrive from a knob ramp over 5 ms. Changes of wave, filter type and oscillator switches crossfade over 64 frames.

**What can change in place.** All parameters except `amp-release`, which sets the reported tail and so the length of the render. A longer release needs a new schedule. User waves live in the opaque state and need new tables, so an edited wave also creates a new instance, built on the preparation worker, and stops held notes.

**H3, continuity.** A provider opts in to in-place changes with a generic descriptor flag. A commit, undo or redo that changes only parameters of an opted-in provider is delivered to the live instance. A schedule replacement that keeps the same instance and the same position does not call `reset()`. Instead the host compares held notes: it sends note-offs for tokens that disappeared and maps unchanged notes to their new tokens. Unmatched notes end normally. Generic code must not name this synth.

**H4, instrument automation (#80).**

1. The target of an automation lane becomes explicit: channel, instrument or insert slot. An instrument parameter must never be confused with the channel's `gain` or `pan`. This changes the project format and needs a migration and an old-file fixture.
2. Values are stored in thousandths of the parameter's unit and interpolate along the descriptor `scale` ([ADR-053](../decisions/0053-device-parameters-in-real-units.md), an owner decision that replaces the earlier normalized storage).
3. Parameter names are resolved to indices when the plan is prepared. The callback sees only indices.
4. The host passes a sorted list of `{offset, index, value}` with the note events, one point per lane every 32 frames, aligned to absolute frames. Processors that do not support it keep block-rate delivery.
5. Assigning another instrument keeps no lane that the new one lacks, and reports what was dropped.

Pitch bend acts directly on pitch (range set by `bend-range`, 0 to 48 st, default 2). Sustain pedal (CC 64), volume (CC 7) and expression (CC 11) act directly on voice release and output level (`(value / 127)²`). Mod wheel (CC 1) and channel pressure ([ADR-058](../decisions/0058-instrument-automation-and-midi-controls.md)) become matrix sources (0 to 1).

These changes touch public or persistent contracts, so each needs a decision record before code.

## 10. User waves, operations and patches

The opaque state holds a version, a count of 1 to 8 and that many waves. A wave is stored in one of two forms: 256 signed 16-bit **points** of one cycle, or 128 **harmonics** with amplitude and phase. Both limit it to 128 harmonics. Editing in the same form is lossless. Editing in the other form converts the wave first. Table building removes DC and normalizes the peak.

`devices.invoke` accepts at most 16 fields and 160 bytes, so edits come in groups of eight. A complete drawing is 32 commands in one batch and one undo step.

| Operation | Kind | Purpose |
| --- | --- | --- |
| `wave-set-points` | mutation | `wave`, `first`, `count`, `p0`–`p7` from −1,000 to 1,000 |
| `wave-set-harmonics` | mutation | `wave`, `first`, `count`, `a0`–`a7` from 0 to 1 |
| `wave-set-phases` | mutation | Same layout, in degrees |
| `wave-copy` | mutation | Fill a wave from a factory shape or another wave |
| `wave-set-count` | mutation | 1 to 8 waves |
| `wave-points`, `wave-harmonics` | query | Read eight values and the stored form |
| `load-patch` | mutation | Replace all parameters and waves with a factory patch |

Ship 16 factory patches, four each for bass, lead, pad and keys or plucks. They are a listening test as much as content. Saving user presets belongs to PRESET-001.

## 11. Design measurements

Throwaway prototypes, run on December 22, 2026 on one core of a shared cloud Intel Xeon at a nominal 2.7 GHz, with GCC 13 and Clang at `-O3`. They guide the choices above. They are **not** evidence for the finished instrument, MSVC or the owner's computer. The kernels had no envelopes, modulation or gain ramps.

| Kernel | Cost |
| --- | --- |
| Table, scalar | 1.0–1.1 ns per copy and sample |
| Table, SSE2 with paired loads | 0.70–0.75 ns |
| Same, two taps, or one tap with phase modulation | 1.13–1.19 ns |
| PolyBLEP saw, SSE2 | 0.84 ns |
| Table, AVX2 with paired loads; with gather | 0.54 ns; 0.49 (Clang) to 0.94 ns (GCC) |
| Filter stage, SSE2; scalar double | 0.95–0.99 ns per channel and sample; 9.4 ns |
| Filter stage on subnormal state, without and with FTZ/DAZ | 34 ns; 0.6–1.4 ns |

| Combined shape at 48 kHz, 256 frames | Share of one core |
| --- | --- |
| 16 voices × 3 oscillators × 4 copies, stereo Low 24 | 0.94 % |
| 16 voices × 3 oscillators × 8 copies, stereo Low 24 | 1.6 % |
| Existing Poly Synth, 16 saw notes, for comparison | 0.23 % |

Strongest unwanted component below 20 kHz for a saw, relative to the fundamental:

| Fundamental | 55 Hz | 220 Hz | 880 Hz | 3,520 Hz | 7,040 Hz |
| --- | --- | --- | --- | --- | --- |
| PolyBLEP | −65 dB | −54 dB | −41 dB | −29 dB | −23 dB |
| 2,048 table, linear, two levels per octave | −76 dB | −90 dB | −103 dB | −116 dB | −123 dB |

With the table lengths of section 6.1, a scan from A0 to G8 gave −81 dB at worst (27 Hz) and −96 dB at the median.

## 12. Acceptance

### 12.1 CPU budgets

Measured at 48 kHz in 256-frame blocks, single thread, all notes held, on a machine recorded in the report. The percentages apply to the machine of section 11. On any other machine, scale them by the ratio of the Poly Synth reference row, measured in the same run.

| Fixture | Patch | Budget |
| --- | --- | --- |
| B0 | Loaded, no notes | 0.02 % |
| B1 | 1 note, 1 saw, Low 12 | 0.1 % |
| B2 | 16 notes, 2 oscillators × 4, Low 12, envelope 2, 1 LFO | 1.2 % |
| B3 | 16 notes, 3 oscillators × 8, Low 24, drive, 2 LFOs, 8 routes | 3 % |
| B4 | B3 with 32 notes | 6 % |
| B5 | B3 with all phase modulation | 4 % |
| B6 | B3 during the release tail, down to silence | Never above B3 |

Also report the slowest and 99.9th percentile block at 64 frames. CI must not fail on absolute time. It fails when B3 grows by more than 30 % against the Poly Synth reference of the same run, using the best of several repetitions.

### 12.2 Automatic tests

- **Splitting:** the same events rendered in calls of 1, 7, 16, 64, 256 and random sizes are bit-identical.
- **Pitch:** within 0.1 cent from A0 to C8 at 44.1, 48, 96 and 192 kHz.
- **Aliasing:** saw, pulse and triangle below −78 dB relative to the fundamental, up to 20 kHz, from A0 to G8. Phase modulation is measured and documented, without a limit.
- **Filter:** response within 0.5 dB of the analytic curve. Stable under full-range cutoff modulation at maximum resonance.
- **Clicks:** level, cutoff, wave change, voice stealing and mode change show no step above the limit set in the test.
- **Real time:** no allocation in `process()`, `reset()` or parameter delivery, checked with a counting allocator. No subnormal slowdown (B6).
- **Voices:** every row of section 8, and 10,000 random events with no stuck note.
- **Repeatability:** two renders are identical, and so are a full render and an excerpt inside the pre-roll, including random and free-phase patches.
- **Contract:** the `[coverage]` checks, operations through preview, commit, undo and reopen, and malformed opaque state rejected.

### 12.3 Listening

The owner judges at least the 16 factory patches, a filter sweep driven by automation, fast mono glide, a dense pad and a note edit during playback. A passing test suite does not close this gate.

## 13. Editor

Same panel style as the Sampler: titled panels, knobs, faders and LEDs, no plain horizontal sliders. Every control maps to a public operation.

```text
+--------------------------------------------------------------------+
| Wave Synth        [ Patch v ]                 voices (o)  level (o) |
+--------------------+--------------------+--------------------------+
| OSC 1  * on        | OSC 2  o off       | OSC 3  o off             |
| [ waveform      ]  | [ waveform      ]  | [ waveform      ]        |
| wave  shape  level | ...                | ...                      |
| pitch fine   pan   |                    |                          |
| unison detune width|                    |                          |
+--------------------+--------+-----------+--------------------------+
| PHASE MOD  SUB  NOISE       | FILTER  [ response curve ]           |
|                             | cutoff res drive key env             |
+-----------------------------+--------------------------------------+
| [AMP] [ENV 2] [ENV 3]       | LFO 1            | LFO 2             |
| [ envelope ]  A | D | S | R |                  |                   |
+-----------------------------+--------------------------------------+
| MATRIX   source > target   amount   (8 slots, LED when active)     |
+--------------------------------------------------------------------+
```

- Envelope stages are vertical faders. An outer arc on a knob shows its total modulation range.
- An oscillator that is off is dimmed and keeps its settings.
- The User wave opens a drawing area with a second view of 128 harmonic bars. One stroke is one undo step.
- The editor repaints at most 30 times per second and only where something changed. It never reads voice state directly; meters use a lossy atomic snapshot.

The generic editor must be usable first, because it already lays out groups as panels. The dedicated layout comes after the sound is accepted. Its host hook must be generic and registered at the desktop composition root.

## 14. Work packages

Gemini takes the well-specified, wide work. Astra takes the inner loops and the callback. The internal boundary is fixed first, so both can start at once:

```cpp
struct TableLevel { const float* samples; std::uint32_t log2_size; };        // size + 1 guard sample
struct WaveTables { std::array<TableLevel, 24> levels; };                    // immutable, shared ownership elsewhere
struct Patch;      // plain physical values of section 5, trivially copyable, no strings
struct ControlFrame; // per-voice results of one tick: increments, gains, a1..a3, amplitude
class Engine {     // no JUCE, project or catalog types
public:
    void prepare(unsigned rate, std::span<const WaveTables> waves);          // may allocate
    void set_patch(const Patch&) noexcept;
    void reset() noexcept;
    void process(const ProcessorContext&, std::span<const ProcessorEvent>, std::span<float> left, std::span<float> right) noexcept;
};
```

| Package | Agent | Content | Needs | Done when | Status (Dec 23, 2026) |
| --- | --- | --- | --- | --- | --- |
| **A1** Kernels | Astra / Gemini (scalar) | Scalar per-sample kernels over plain arrays (`kernels.hpp`), H1 FTZ/DAZ guard, benchmark B0–B6 + Poly Synth reference | Nothing | Kernels tested; costs recorded on Linux (`B3 = 9.85%` raw / `4.13%` normalized scalar) | Done (scalar + H1) |
| **G1** Skeleton | Gemini | Provider, 110 descriptors of section 5, `Patch` conversion, silent processor, discovery delta (40,903 bytes) | Nothing | Exact section-5 IDs, defaults, conditions, min/def/max Patch conversion | Done (Task 1) |
| **G2** Tables | Gemini | Double-precision IFFT, 24-level builder, factory waves (196.1 KiB/wave), aliasing (< −85 dB) & pitch (< 0.1 ct) tests | Boundary above | Section 12.2 aliasing and pitch limits pass | Done (Task 2) |
| **G3** Control logic | Gemini | Envelopes, LFOs, seeded random, 32+8 voice allocator as pure separately tested units | G1 | Every row of sections 6.3 and 8 + 10,000 random events tested | Done (Task 3) |
| **A2** Engine | Gemini (scalar) | Tick scheduler, dense active list, compiled patch/routes, unison, PM (440 Hz 1:1 sine PM aliasing −91.4 to −91.6 dB), Mono/Legato/glide, level/wave crossfades, `deliver()`, registration | A1, G1–G3 | `[coverage]`, all 110 audible parameters, splitting, click, repeatability, allocation & save/undo tests pass | Done (Tasks 4–5, awaiting owner listening) |
| **G4** User waves | Gemini | Opaque state (`KJWS` v1), 1–8 waves (256 points or 128 harmonics), section 10 operations (`wave-set-points`, `wave-set-harmonics`, `wave-set-phases`, `wave-copy`, `wave-set-count`, `wave-points`, `wave-harmonics`), table rebuild in `prepare()`, fuzz & aliasing tests | G2, owner listening | An agent can draw, read back, undo and render a wave | Done |
| **MIDI controls** | Gemini | Pitch bend (`bend-range`), sustain pedal (CC 64 + host sustain release tail), volume (CC 7), expression (CC 11), mod wheel (CC 1) and pressure matrix sources, split-invariant ramping | A2 | Bend within 1 ct, 10,000 random note/pedal events, splitting & excerpt/export tail pass | Done |
| **H2** Scales | Claude | Descriptor `scale`, knob taper, discovery and quantities: done by [ADR-053](../decisions/0053-device-parameters-in-real-units.md), with `quadratic` for detune and times | PR #110 merged | Cutoff knob and API agree at every point | Done |
| **H3 + H5** Continuity | Claude | Section 9 continuity, in-place edits, 64 retained tracks | PR #110 merged | Editing a note or turning a knob while playing never cuts other notes | Done by [ADR-065](../decisions/0065-instruments-edited-in-place.md) |
| **H4a** Automation model | Gemini | Target type, format migration, commands, reads, diff, combination, arrangement lanes | H2 | Old projects open unchanged; lanes survive every workflow | Done by [ADR-058](../decisions/0058-instrument-automation-and-midi-controls.md) |
| **H4b** Automation delivery | Claude | Resolved indices, 32-frame points, fallback for other processors. | H4a, A2 | A cutoff sweep is identical for every block size | Done by [ADR-066](../decisions/0066-instrument-automation-points.md) |
| **G5** Patches, H6 | Claude | 16 patches, `load-patch`, live knob drags | A2, H3 | Owner listening | Done, accepted December 24, 2026 |
| **A3** Optimization | Claude | SSE2 replacement of `kernels.hpp`, profile B0 to B6 on Linux and MSVC | A2, G4 | Budgets met on MSVC, or the miss is explained with a profile | Done on Linux ([measurements](../engineering/native-wave-synth.md#cpu-cost)); the CI package job reports MSVC |
| **G6** Panel | Claude | Section 13 | G5 accepted | Screenshots at 100, 150 and 200 % | Implemented ([ADR-068](../decisions/0068-dedicated-device-panels.md)), owner review open |

First day: A1 for Astra; G1, then G2, for Gemini. A1 touches only new files, the test list and `modules/audio/playback.cpp`, which PR #110 does not change. H2 and H3 wait because #110 changes the device contract, the instrument editor and the workspace.

Rules for both agents: one package per pull request; an optimization needs a before and after measurement in the pull request; keep the scalar reference for tests; never weaken a test to pass a budget.

## 15. Open points and risks

| Point | Handling |
| --- | --- |
| Prototype costs come from a virtual machine and from GCC and Clang | A1 repeats them on MSVC before A2 starts |
| Phase modulation and drive can alias | Measure in A2. Consider 2× oversampling only if listening shows a problem |
| H3 changes behavior shared with VST3 instruments | Limit token mapping to providers that opt in; run the isolation tests |
| 110 parameters make discovery long for agents | G1 measures the response; discovery of one device type may be needed ([#75](https://github.com/gabrielezed/kj-daw/issues/75)) |
