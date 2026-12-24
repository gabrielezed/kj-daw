# ADR-065 | Automation points for retained instruments

Status: proposed, implemented for INST-003 (H4b). Owner listening is open.

**Context.** [ADR-058](0058-instrument-automation-and-midi-controls.md) lets lanes drive instrument parameters. The host delivered each value once per host block, and the instrument looked the parameter up by name in the callback. The same sweep therefore sounded different at 64 and at 512 frames, and a render could differ from playback.

**Decision.**

- **Opt in per provider.** `InstrumentProvider::timed_parameters` asks for points instead of `deliver()`. Wave Synth sets it. Effects, VST3 instruments and other retained instruments keep one delivery per block.
- **Points travel with the block.** `ProcessorContext::parameters` is a list of `{offset, index, value}`, ordered by offset and then index. The value is in the unit of the descriptor. The index is the position in the provider's parameters, resolved when the mix plan is prepared, so the callback compares no names.
- **A fixed grid.** Each lane has one point at every multiple of 32 frames of the arrangement (`parameter_point_frames`). A value that did not change is left out. After a seek, a loop wrap or a new instance, one extra point at the first frame gives every lane its value there, before any note.
- **The list cannot overflow.** The scratch memory holds a point for each of 512 parameters at every grid frame of a 256-frame block, plus the starting one: 4,608 entries. No value is ever dropped.
- **The lane wins over the knob.** A parameter with a lane ignores previews and commits of its value while the lane exists, as effects do.
- **Wave Synth** splits its block at the offsets. Level, cutoff and pan ramp over the 32 frames to the next point instead of the 5 ms of a knob, so the result trails the lane by at most 32 frames.

**Measured.** Sweeps with 3 and with 20 lanes are bit-identical in host blocks of 7, 32, 64, 100, 128, 256 and 512 frames, and the callback allocates nothing. The knob ramps of the engine accumulated rounding errors that depended on the block, so they now compute each value from the elapsed frames.

**Alternatives.** Smaller host blocks would cost every device and still depend on the start of the stream. Ramps with a start and an end value would need a second rule for curved segments. Calling `deliver()` with an offset would keep the lookup by name and need a queue in every instrument.

**Consequences.** An instrument that opts in must give the same result however its block is split. Points of effects would need the same change in their block processing.

**Reconsider** when an effect or hosted plug-in needs timing finer than a block. VST3 parameter queues can carry the same points.
