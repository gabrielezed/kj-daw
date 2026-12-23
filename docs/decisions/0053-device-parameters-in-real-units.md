# ADR-053 | Device parameters and automation in real units

Status: proposed and implemented for [#101](https://github.com/gabrielezed/kj-daw/issues/101). The owner chose to convert saved projects too, instead of keeping positions in the file. Extends [ADR-029](0029-processor-effects.md) and [ADR-039](0039-device-parameter-semantics.md), and replaces their rule that continuous effect values are normalized.

**Context.** Native effects stored 0 to 1 positions. A filter cutoff of 0.55 meant 893 Hz, but only the provider knew it: discovery could not say so, an agent had to guess the curve, and the filter hid its response in the ranges of another position. Automation stored millionths of that position.

**Decision.**

- `ParameterDescriptor` gains `scale`. `linear` and `logarithmic` parameters hold their published unit, such as Hz, ms, dB or a ratio. `normalized`, the default, keeps the previous meaning and is what hosted VST3 parameters use, because the format defines them as positions.
- `quadratic`, added for Wave Synth, maps a position to its square along the range. It suits envelope times and detune, which need fine control near a minimum of zero that a logarithm cannot reach.
- An automation point on a scaled parameter is stored in thousandths of its unit (`8000000` is 8 kHz). Points interpolate along the scale, so a sweep of a logarithmic parameter moves by equal ratios and an old curve keeps its shape. `normalized` lanes keep millionths. A lane is read at the schema of the state it automates, so the project format does not change.
- All eight processor effects move to schema 2. A provider that changes the meaning of a parameter registers `migrate` for states and `migrate_automation` for lane values. `upgrade_effects` applies both to the whole project when a session opens it, prepares a batch, undoes, redoes or combines, so a state and its lanes never disagree. Playback converts on its own when it receives a project no session has opened.
- Clients can write a number with its unit wherever a parameter value or automation point is accepted: `120hz`, `1.5khz`, `250ms`, `-6db`, `4:1`. The unit must match the parameter. Slot 0 `gain` accepts dB. Discovery publishes `scale`, `unit` and the accepted encodings.
- The filter response and the EQ shape are choices. EQ gains low and high shelves. Choices are not automatable; an existing lane on the filter mode still plays.
- The desktop builds an effect panel of knobs and LEDs from descriptors, with the scale as the knob taper, and labels automation lanes with the unit.

**Alternatives.**

1. Keep positions in the file and publish a mapping. Smaller, but every reader of the file, a diff or an export still needs the provider to know what a value means. The owner rejected it.
2. Store floating-point automation values. It would change the file format, comparison and combination for a precision that thousandths already exceed audibly.
3. A project-format migration. Storage would need to know every provider's old curves, against the extension boundary.

**Consequences.** Conversion rounds to a thousandth of the unit, below audibility. Clients that wrote 0 to 1 positions for these effects must send real values; the refusal names the range and unit. An earlier KJ build shows a schema 2 effect as unavailable and preserves it instead of misreading it. A converted project cannot be downgraded.

**Reconsider** when a parameter needs a curve other than linear, logarithmic or quadratic, or when hosted plug-ins publish a reliable unit mapping.
