# ADR-067 | Effects edited in place, exact automation, readings and listening controls

Status: proposed, implemented for MIX-004 (#172, FX-H1, H2, H3 and H5). Owner listening is open.

**Context.** The knob of a native effect was silent until its release. The commit then rebuilt the effect, so its detector and tails started from zero. Lanes moved an effect once per host block, looked up by name in the callback. An effect could not report a gain reduction. The new compressor, limiter, EQ and multiband need all four, and hosted effects must not change.

**Decision.** Effects use the contracts that instruments got in [ADR-065](0065-instruments-edited-in-place.md) and [ADR-066](0066-instrument-automation-points.md). A provider opts in to each part. The host names no device.

- **Edits in place.** `in_place_changes` now also applies to inserts. `DeviceHosting` sends commits, undo, redo and knob previews to the running effect with `deliver()`, and the schedule is reused. Escape, a closed window or a rejected commit send the saved value back.
- **Automation points.** `timed_parameters` sends points every 32 arrangement frames, at the position the effect hears after the latency of the chain before it. The points of one device lie next to each other in the mix plan. The scratch memory serves one device after the other.
- **Parameters that need a new instance.** `ParameterDescriptor::restarts` marks a value that moves latency or memory, such as look-ahead. The catalog refuses such a parameter with `automatable`. It is not previewed, and discovery publishes `restarts`.
- **Readings.** A provider declares up to 24 `ReadingDescriptor` (16 before [ADR-070](0070-signals-of-running-effects.md)) with unit and range. The processor publishes one entry every 10 ms of audio through `ReadingFeed`, a ring of 256 entries of atomics. The writer never waits. A reader detects entries that were replaced while it copied them. The largest value of an interval is what matters, so several readers can combine entries on their own. `transport.meters` returns the largest values of the last 100 ms as `effects`.
- **Listening controls.** `listening` declares switches for the person who listens, such as hearing only what the effect changes. They use `deliver()` on the live instance. The host keeps them per slot for the open project, sends them to a replacement instance, and never writes them to the project, a render or an export.

**Coverage.** Parameters use the existing operations and reads. Readings are in the public live read. Listening controls stay local under exception 4 of the [coverage invariant](../specifications/05-universal-api.md#full-api-coverage-invariant): they change what the speakers play and nothing in the project. An agent hears the same comparison by rendering with the insert bypassed.

**Alternatives.** A queue of measurements would block or need one reader. Saving listening controls would export a difference signal by mistake. A block of 32 frames for the whole mix would cost every device.

**Consequences.** An effect that opts in must give the same result however its block is split, and must smooth a value that arrives by `deliver()`. A `restarts` change still replaces the schedule, as every effect edit did before. Older native effects and VST3 effects keep one delivery per block and a rebuild per edit.

**Reconsider** when readings are not enough. Spectra for the EQ came with [ADR-070](0070-signals-of-running-effects.md).
