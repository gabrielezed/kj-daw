# ADR-103 | One switch for a whole effect chain

Status: proposed, implemented for MIX-012 (#252).

**Context.** To hear a track without its effects, the musician turned off every insert, then had to remember which ones were already off.

**Decision.**

- **A switch on each track, group and the master**, `inserts.bypass-all channel bypass`, stored as `effectsBypass`. The `bypass` of each insert is not touched, so the chain comes back exactly as it was. Preview, undo, comparison, combination and descriptions treat it like mute. The instrument, polarity, fader, pan, sends and automation data stay as they are.
- **A lamp beside FX** in the track header and the mixer strip, and **Chain** in the FX panel. A click on FX still opens the chain. FX is filled while an effect plays, plain when none does and struck through while the chain is bypassed.
- **Live playback keeps the effects of a bypassed chain running.** The switch is a 5 ms fade between the output of the chain and its input, which waits as long as the chain takes. The schedule, every delay and the state of every effect stay, so there is no gap, no click and no compressor that starts afresh.
- **Monitoring of an input follows the switch** (ADR-101), without waiting: the player hears the dry input at once.
- **Renders leave the chain out.** They match a render with every insert bypassed by itself, tail included.
- **Format 32** writes an `effects-bypass` record before the inserts of such a channel. Other channels are written as before.

**Alternatives.** One `inserts.bypass` per effect loses which ones were off. Dropping the effects from the live schedule would save their CPU, but each change would restart playback and its delay compensation, which makes a comparison by ear unreliable. A click on FX that bypasses would change a gesture in use.

**Consequences.** Bypassing a chain does not lower the CPU load or the latency of playback. Bypassing or removing its effects one by one still does. Each chain with latency holds one more delay line while it can play. An earlier KJ refuses format 32.

**Evidence.** `tests/unit/effects_bypass.cpp` compares renders on a track, a group and the master, live output sample by sample and the fade. The continuity verification switches a running chain. The desktop verification clicks the lamps.
