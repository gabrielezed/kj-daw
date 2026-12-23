# ADR-055 | Sidechain keys

Status: proposed and implemented for [#81](https://github.com/gabrielezed/kj-daw/issues/81), the native half of ROUTE-002. Extends [ADR-029](0029-processor-effects.md) and [ADR-031](0031-serial-compensation-proposal.md). The owner chose a Pre/Post selector per effect.

**Context.** A kick could duck a bass only through hundreds of volume points. A detector that follows another channel needs that channel processed first, and both signals on the same frame.

**Decision.**

- An insert gains a key: a track or group and a tap. Channel zero means the effect listens to itself. `inserts.set-key channel slot source pre` sets it. Only providers that declare `key_input` accept one, today `kj.compressor` and `kj.gate`.
- The Pre tap is after the source's effects and before its fader, pan and mute. The Post tap follows them. The solo of another track silences the source in the mix but not in what it drives, so soloing the bass keeps its ducking, and so does a stem of it.
- `ProcessorContext` carries the key as two spans of the length of the block. They are empty without a key. A key channel that plays nothing is silence.
- Outputs, sends and keys form one graph of tracks and groups. It must have no loop, and an edit that closes one is refused. With a key in the project the mix follows that order. Without one it runs exactly as before.
- The mix aligns the two sides. A key that is early waits in its own delay line. A key that is late delays the effect's input, and that wait counts in the chain latency that ADR-031 compensates. Both lines come from the same budget.
- Removing a track or group returns the effects that listened to it to their own input, in the same undo step.
- Project format 20 appends the key to `insert` records that have one.

**Alternatives.** Feeding the detector from a send would tie its level to the mix and need a silent group per key. Listening to the previous block would avoid the ordering, but ducks up to 256 frames late and changes with the block size.

**Consequences.** `kj-headless graph` shows `key` edges, so the planned parallel scheduler sees the dependency. A group whose tracks are all silenced by a solo gives a silent key. An earlier KJ refuses format 20.

**Reconsider** when hosted plug-ins get sidechain buses, or when an effect needs more than one key.
