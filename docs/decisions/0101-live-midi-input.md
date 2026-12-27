# ADR-101 | Live MIDI input

Proposed for [#170](https://github.com/gabrielezed/kj-daw/issues/170) and [#253](https://github.com/gabrielezed/kj-daw/issues/253). The portable queue and key tracking have tests. Desktop integration and instrument verification remain open.

## Ownership and failure

Each input and the typing keyboard need separate producer slots. Concurrent callbacks cannot safely share one single-producer ring. The audio thread owns the read index and a key ledger per slot. Each attack receives a distinct token. Repeated notes end in attack order on the same source, channel and pitch. The ledger defers ends while the pedal is down to keep a pedal on one input from holding notes on another. CC 121 clears pedal holds while preserving keys still down. CC 120 and 123 end every voice on that channel. System messages never enter the ring.

A full ring invalidates its generation. On the next drain the consumer releases the old destination and skips stale input, including a write that straddled the reset. This can lose a chord. It bounds recovery even when the missing message was a note-off. Stop the producer before reusing a slot. Keep the old destination until the consumer has acknowledged release. Focus loss affects the typing slot alone.

The mixer must reserve emergency releases before admitting attacks. A ledger can emit up to 64 ends and four neutral controls. If scheduled traffic leaves insufficient room, split processing at event boundaries or defer new attacks and report overload. The queue's rejection callback requires a sink with that reserve. It cannot itself guarantee processor capacity.

## Timing

Use one monotonic clock for arrival and callback entry. Windows audio host timestamps can be absent. Schedule one hardware buffer after arrival, rounding to the nearest frame. Deliver late input at offset zero and retain future events. At 48 kHz, 128 frames cost 2.67 ms and 512 cost 10.67 ms before device latency. Reconsider the delay if driver measurements show frequent late arrivals.

At c8b084b, the Linux Release and sanitizer runs of the live MIDI tests passed. A separate simulation used 120,000 alternating attacks and releases per configuration spaced 13,171 microseconds apart. Callback entry was the ideal buffer boundary rounded to microseconds. The probe counted calls to scalar operator new during parsing, enqueue, drain and ledger updates. It observed zero and matched 60,000 attacks with 60,000 ends per configuration. Only the queue indices and generation use atomics, which must be lock-free at compile time. This does not cover a driver, a processor or the complete callback.

| Sample rate | Frames | Mean simulated delay (ms) | Peak-to-peak variation (ms) |
| --- | --- | --- | --- |
| 44100 | 128 | 2.903 | 0.024 |
| 44100 | 512 | 11.610 | 0.024 |
| 48000 | 128 | 2.667 | 0.021 |
| 48000 | 512 | 10.667 | 0.021 |

## Integration decisions to verify

Use the production mixer for monitoring with the arrangement cursor stationary and scheduled sources suppressed while stopped. Sleep after releases and tails. A second mixer implementation would have to duplicate sends and compensation. Keep live ownership independent of project revision. A schedule change currently resets some lanes, including isolated instruments. Verify that the destination survives before adopting this design.

Prepared instruments need a bounded live contract for changing pitch, level and release time. A fixed future end alone is insufficient. The reference oscillator fades before its end, so replacing its length exactly at key up would truncate the fade. Compare samples through the release boundary before choosing a replacement offset. Retain the immutable offline modulation path of ADR-058.

Expose names only under device.read for local enumeration, since device names can identify a musician. Saved routing belongs to project reads and edits. Enabling ports remains local to the musician. No API or persisted state has changed in the portable layer.
