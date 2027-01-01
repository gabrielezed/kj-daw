# ADR-152 | Native modulation effect and the shared moving delay line

Status: proposed, implemented for MIX-015 (#334). Extends [ADR-029](0029-processor-effects.md) and uses the shared
moving delay line in `providers/native/dsp/modulated_delay.hpp` written for the delay extension (#333).

**Context.** KJ had no native shaper for width, thickness or comb sweeps without third-party plug-ins. Chorus needs
several short moving voices; a flanger needs one very short moving delay with positive or negative feedback. Both
read a delay line at a continuously moving fractional position.

**Decision.**

- **One provider, two modes.** `kj.modulation` (schema 1) has `mode` Chorus or Flanger, Rate in Hz or synced to
  the note values of `kj.delay`, Depth, Base Delay, Feedback with polarity (-95 to +95 %), Mix, Voices (chorus),
  Stereo Phase, Low Cut on the wet signal, and LFO Shape (sine or triangle). Continuous controls are automatable;
  choices and voice count are not, following the device contract.
- **Shared delay line.** The provider uses `providers/native/dsp/modulated_delay.hpp` unchanged from MIX-014. The
  ring is allocated in `activate()` and read with Catmull-Rom cubic interpolation. Linear interpolation is kept in
  the shared module for comparison and older paths but the effect uses cubic.
- **Timing.** Free Rate runs a continuous phase accumulator from the first block, so different block sizes agree.
  Synced LFO phase is derived from the project clock and frame: one note value is one full cycle from the song
  grid, so a render and a seek to the same song position produce the same phase. At 120 BPM a quarter note is
  24,000 frames; starting at 0 or at any whole cycle gives identical output.
- **Smooth changes.** Continuous controls smooth over 5 ms. A change of mode, voices, LFO shape or sync crossfades
  the old and new wet paths over 20 ms. Feedback is limited below oscillation (-95 to +95 %) and a soft safety
  bound above ±1.5 keeps extreme settings finite while preserving the exact linear comb response at normal levels.
  Low Cut is a warm 12 dB per octave high-pass on the wet path, bypassed at 20 Hz.
- **Panel and access.** A dedicated panel in the knob, menu and LED style shows an animated movement display
  (two LFO cycles and the moving delay taps) in both themes. Every control is a descriptor reachable through
  `inserts.add`, `inserts.set-parameter`, automation for continuous parameters, preview/commit/undo, persistence,
  discovery, headless, live and MCP without provider-specific code.

**Alternatives.** A phaser uses all-pass filters rather than a delay line and is left as a possible third mode
later. Separate chorus and flanger providers would duplicate the shared line and LFO. Running the LFO from a free
accumulator even when synced would make a seek differ from a render; deriving synced phase from the song clock
avoids that. Tremolo and auto-pan do not need a delay line and stay out of scope.

**Consequences.** Output is block-size independent and interpolation errors stay low. The synced LFO phase changes
on the grid at tempo changes, and a sync or mode change while playing uses the short wet crossfade instead of a
click. Reconsider a phaser mode or additional LFO shapes after owner listening.
