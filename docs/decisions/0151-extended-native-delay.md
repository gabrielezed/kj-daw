# ADR-151 | Extended native delay and a shared modulated delay line

Status: proposed, implemented for MIX-014 (#333). Extends [ADR-029](0029-processor-effects.md) and
[ADR-054](0054-grid-effects-and-automation-shapes.md).

**Context.** `kj.delay` was the first minimal effect: equal left and right times, no tone in the tail, no
modulation, feedback capped at 60 %, and an abrupt jump when Time or Sync changed. The delay extension and the
native chorus/flanger (#334) both need a delay line read at a moving, interpolated position.

**Decision.**

- **Same provider, schema 3.** `kj.delay` stays the stable type ID. Schema 3 adds the stereo, tone, movement,
  character, ducking and time-change controls. `migrate` converts schema 1 positions and schema 2 values, fills the
  new controls with their neutral defaults, and sets Right Time from the old single Time so turning Link off does
  not jump. No project format change is needed because processor effect state already carries its schema.
- **Neutral states keep the old arithmetic.** While the new controls and Time/Sync at their starting values remain
  untouched, the processor runs the earlier free and synced algorithms verbatim, including the grid warp through
  tempo changes and the two-second synced line. A static migrated or newly saved project with these controls at
  their neutral values therefore renders sample-identically. Once a control or Time/Sync moves, the extended
  engine takes over without resetting the delay history, smooths continuous controls over 5 ms, and rounds a free
  time to whole frames whenever Mod Depth is zero. An old project with automated Mix or Feedback therefore still
  matches the old effect apart from that smoothing, with no fractional interpolation or treble loss.
- **Shared delay line.** `providers/native/dsp/modulated_delay.hpp` holds a self-contained ring with integer,
  linear and Catmull-Rom cubic taps. The delay and #334 use the same file unchanged. Allocation happens only in
  `activate()`; the callback has no allocations or locks.
- **Extended engine.** Left and right have separate times (free or synced) with a Link switch. Ping-Pong crosses
  the feedback path so repeats alternate sides, and Width adjusts the wet stereo image. Low Cut and High Cut are
  12 dB per octave filters inside the feedback path, so the first repeat stays dry and later repeats get thinner
  or darker. Saturation is a soft curve in the feedback path. Ducking lowers the wet signal by up to 24 dB while
  the dry input plays. Modulation moves the read position with a sine LFO; its phase derives from the running
  frame so renders, seeks and block splits agree.
- **No clicks on Time, Sync or mode changes.** Time Mode chooses Crossfade (two taps blended over 30 ms) or Glide
  (the read position slews toward the new time, up to half a sample per sample). A running crossfade keeps its
  target fixed and finishes before a newer target starts the next fade, so a continuous Time drag or automation
  ramp stays clean. The transition state is reset on clear but survives block splits. Feedback is defined up to
  95 %, below oscillation; saturation and the filter path remain bounded at that maximum. Free time reaches
  4001 ms; synced times keep the two-second rule.
- **Panel and access.** A dedicated panel in the knob, fader and LED style shows the left and right repeat
  timeline with decay, tone, stereo and modulation cues, in both themes. Every control is an ordinary descriptor:
  saved in the device state, writable by `inserts.set-parameter`, continuous controls automatable, undoable and
  visible through discovery, headless, live and MCP without provider-specific code.

**Alternatives.** A new provider would preserve the old code untouched but fork the user-visible effect and
require a migration path in projects and presets anyway. Storing a hidden legacy flag would make neutral new
projects differ from old ones. A single time-change rule would drop either the clean crossfade or the tape-like
pitch glide the owner asked to decide between; offering both costs one non-automatable choice.

**Consequences.** Old static projects are bit-identical; a project that automates Time in the old style now
crossfades instead of clicking, which is the requested change. Long feedback settings still use the existing
ten-second tail for free times; exports that need the full decay should keep rendering longer. The memory for the
longest free time and modulation is reserved at activation, not in the callback. Reconsider a dedicated tail
policy or fractional-delay interpolation chosen per mode if owner listening asks for it.
