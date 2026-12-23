# ADR-054 | Effects on the project grid, curved automation and repeated ranges

Status: proposed and implemented for [#117](https://github.com/gabrielezed/kj-daw/issues/117). Extends [ADR-029](0029-processor-effects.md) and [ADR-053](0053-device-parameters-in-real-units.md).

**Context.** A trance gate on one track took 1,759 volume points and a pumping bass 390 more. A gate that only knows the tempo at the start of a block drifts across a tempo change, and a delay in milliseconds cannot stay on the beat.

**Decision.**

- `ProcessorContext` carries a `MusicalClock`, valid during `process()`: tick to frame and back through the project's exact tempo map. A processor finds the frame of a grid line instead of estimating it, so ramps, seeks, loops, exports and uneven blocks agree. The clock is null where the host has none, which today is an isolated plug-in process. It is not part of the isolation protocol.
- `kj.step-gate` is a native effect: 16 or 32 steps from a quarter to a thirty-second, a level and a length per step, depth, attack and release. The pattern starts at tick zero. A step of length 100 joins the next one. Step values are not automatable, depth, attack and release are.
- `ParameterDescriptor` gains the presentation hint `bank`: parameters with the same bank are the steps of one pattern. The generic effect panel draws a bank as a row of faders, and one drag across it is one transaction. It names no effect.
- `kj.delay` gains `sync`, from a thirty-second to a half note, off by default. While the tempo moves, the audio between two grid lines is read over the next stretch, so repeats keep landing on the grid. A value longer than the two-second line halves until it fits.
- An automation point gains `curve`, from -100 to 100: the shape of the segment that starts there. 0 is straight. The shape is `(exp(k t) - 1) / (exp(k) - 1)` with `k = 0.08 curve`, along the parameter's scale. A piece of such a segment has the same shape with its share of the curve, so cutting one keeps it.
- Project format 19 appends the curve to `point` records that have one. Straight points keep two fields, and formats 11 to 18 load as straight. In operation records a point is `tick:value~curve`.
- `automation.repeat-range channel slot parameter start end times` writes the lane's shape between two ticks again right after it. The copies replace what they cover and the lane goes on afterwards as before. A range that ends on the value it starts with joins without a step.

**Alternatives.** Automation clips that stay linked to their source would let one edit change every copy. They need their own placement, identity and arrangement editing, so they stay open. A sampled curve would need no format change, but costs hundreds of points and cannot be edited as one gesture. A swing parameter for the gate waits for a project-wide groove.

**Consequences.** One gate insert replaces the point lists. An earlier KJ refuses format 19, as for every new format.

**Reconsider** when linked automation clips or groove templates arrive, or when hosted plug-ins need the clock across the process boundary.
