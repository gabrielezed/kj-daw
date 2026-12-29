# ADR-127 | MIDI clock sending

Proposed for MIDI-IO-001 D, [#170](https://github.com/gabrielezed/kj-daw/issues/170). This extends [ADR-126](0126-external-midi-output.md).

## Decision

The musician enables Send clock for each output in Settings > MIDI. The switch and offset are local preferences, off and zero for an old entry. Agents with `device.read` can observe the switch. Project data and its format do not change. KJ is the clock source and continues to ignore incoming clock and transport messages.

[MIDI Association message summary](https://midi.org/summary-of-midi-1-0-messages) defines 24 timing clocks per quarter, Start, Continue and Stop as single-byte real-time messages, and a 14-bit Song Position Pointer in units of six clocks with the low seven bits first. KJ's 960 ticks per quarter place each clock at `40 * k` and each pointer unit at 240 ticks. KJ computes each frame from the playing plan's tempo index, including ramps and pattern tempo, without adding rounded intervals. These rules agree with the published MIDI 1.0 summary.

## Transport

No pulses run while stopped, paused or in count-in. Start at zero sends FA and the first F8. Elsewhere the next sixteenth gets F2 and FB followed by F8. Start or Continue is scheduled one millisecond before its first pulse where possible. If the next sixteenth exceeds 16,383, KJ sends pulses without F2 or FB and reports the limit. Playback that merely passes the limit continues normally.

Stop, pause, seek, device stop, port disable, clock disable, project close and exit discard pending pulses. The sender sends FC once if its receiver is running. A seek while playing joins again. At the end, queued pulses and FC retain their presentation times, including the audio tail. Audio dropout shifts queued clock deadlines along with the note deadlines and preserves transport state.

A pattern loop whose length is a multiple of a sixteenth runs across its seam. Other pattern lengths send FC and FA at the seam. Loop recording sends FC at each seam, then F2 and FB for the next sixteenth. A selection without a sixteenth sends pulses only. A clock switched on or reconnected during playback joins in the same way.

A graph or mix change that keeps the tempo and position must preserve every pulse and must not restart transport. A tempo or version replacement invalidates pending pulses after the sender acknowledges its last output. If the next index follows the last sent index, clock continues. Otherwise KJ stops and joins again. The retired version cannot submit clock during an overlap.

## Threads and timing

Each port has its own bounded clock queue and sender. Clock has priority over simultaneous channel messages and never touches the note ledger. Queue overflow invalidates pending pulses, stops the receiver and requires a new position and Continue. The consumer owns receiver state and closes it with FC. The audio callback never calls a driver, allocates, locks or logs for clock.

Clock uses the same presentation time, audio compensation, device latency, local offset and bounded read-ahead as external notes. The clock queue can shift pending deadlines after a callback discontinuity without releasing notes. System messages never enter the echo filter. F8 does not illuminate the output activity lamp.

## Verification

Fake ports cover pulse times, transport, loops, sender independence and cancellation in `tests/unit/midi_output.cpp`. Callback allocation and live recording are covered in `tests/unit/live_midi.cpp`. The measured sender reports are fake-sink results, separate from a real MIDI interface. [Verification and hardware checks](../verification/midi-output.md) retain the results and limits.
