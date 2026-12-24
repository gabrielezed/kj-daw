# ADR-072 | Signals of running effects, compared channels and renamed parameters

Status: proposed, implemented for MIX-006 (#174). The owner approved the EQ and its panel.

**Context.** [ADR-067](0067-effects-edited-in-place.md) gave effects up to 16 readings and asked for a new look when the EQ needs spectra. The EQ shows the spectrum before and after its bands, of its key, and of another track. Its panel moves several bands in one gesture. Its 16 bands also need one reading each plus two levels, and its old parameters have new names. No generic code may name the EQ.

**Decision.**

- **Signals.** A provider declares up to four `SignalDescriptor`. The processor writes them as stereo sound into a `SignalFeed`, a ring of at least a quarter of a second. The writer never waits and readers detect replaced frames, as with readings. All analysis happens outside the audio callback, with `Spectrum` in `modules/signal/`.
- **Public spectra.** `transport.meters` adds `spectra` to an effect with signals: 31 third-octave levels in dBFS from 20 Hz to 20 kHz for each signal. That is a small, stable shape that an agent can compare across effects. Device discovery publishes `signals`.
- **A compared channel.** An open panel can name one track or group, and the audio host copies its sound after the fader. This is presentation. An agent gets the same comparison from the per-track analysis of a render.
- **Gestures over several parameters.** `DevicePanelHost::preview` and `write` take a list. A preview reaches the running device and a write is one commit of ordinary parameter operations, so one gesture is one undo step.
- **24 readings** instead of 16.
- **Renamed parameters.** `migrate_parameter` gives the present name of an older parameter, so its automation lanes stay alive. `migrate_automation` and `migrate_parameter` now receive the saved device state instead of only its schema, because a converted value can depend on the others.

**Alternatives.** Spectra computed in the callback would cost every playback and fix one resolution. Readings for each third octave would need 93 values per entry. Removing old lanes on opening, which #174 allowed, would lose work.

**Consequences.** A device with signals copies its sound all the time. An EQ without bands, which does little else, takes 0.16 % of a core. A device whose lane values depend on a second automated parameter still converts them only approximately, and must say so.

**Reconsider** when a hosted plug-in should offer signals, or an agent needs finer spectra than third octaves.
