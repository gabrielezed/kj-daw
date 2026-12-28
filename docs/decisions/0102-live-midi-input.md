# ADR-102 | Live MIDI input

Proposed for [#170](https://github.com/gabrielezed/kj-daw/issues/170) and [#253](https://github.com/gabrielezed/kj-daw/issues/253). Increment A is under verification. See the [Windows checklist](../verification/windows-midi-input.md).

## Ownership and failure

Each input and the typing keyboard need separate producer slots. Concurrent callbacks cannot safely share one single-producer ring. The audio thread owns the read index and a key ledger per slot. Each attack receives a distinct token. Repeated notes end in attack order on the same source, channel and pitch. The ledger defers ends while the pedal is down to keep a pedal on one input from holding notes on another. CC 121 clears pedal holds while preserving keys still down. CC 120 and 123 end every voice on that channel. System messages never enter the ring.

A full ring invalidates its generation. On the next drain the consumer releases the old destination and skips stale input, including a write that straddled the reset. This can lose a chord. It bounds recovery even when the missing message was a note-off. Stop the producer before reusing a slot. Keep the old destination until the consumer has acknowledged release. Focus loss affects the typing slot alone.

Nine independent queues serve typing and up to eight ports. The consumer caps held voices at 64 across sources. It admits a bounded prefix into a 512-event batch with room for releases and neutral controls even if a pedal flush coincides with panic. Sub-blocks use the existing MixScratch storage. Scheduled events keep their full capacity in a distinct processor call. Capacity exhaustion raises a desktop warning and ends notes. Losing focus releases typing keys alone.

A worker enumerates and opens JUCE devices using the default Windows backend. A failed open leaves the switch enabled for retry. The callback reads a monotonic stamp, filters channel messages and publishes to its own port queue. The desktop stores enabled IDs and their display names locally. Format 33 saves only the track's chosen ID, label and channel. Empty IDs and labels select all inputs. Channel zero selects all channels.

## Timing

Use one monotonic clock for arrival and callback entry. Windows audio host timestamps can be absent. Schedule one hardware buffer after arrival, rounding to the nearest frame. Deliver late input at offset zero and retain future events. At 48 kHz, 128 frames cost 2.67 ms and 512 cost 10.67 ms before device latency. Reconsider the delay if driver measurements show frequent late arrivals.

At c8b084b, the Linux Release and sanitizer runs of the live MIDI tests passed. A separate simulation used 120,000 alternating attacks and releases per configuration spaced 13,171 microseconds apart. Callback entry was the ideal buffer boundary rounded to microseconds. The probe counted calls to scalar operator new during parsing, enqueue, drain and ledger updates. It observed zero and matched 60,000 attacks with 60,000 ends per configuration. Only the queue indices and generation use atomics, which must be lock-free at compile time. This does not cover a driver, a processor or the complete callback.

| Sample rate | Frames | Mean simulated delay (ms) | Peak-to-peak variation (ms) |
| --- | --- | --- | --- |
| 44100 | 128 | 2.903 | 0.024 |
| 44100 | 512 | 11.610 | 0.024 |
| 48000 | 128 | 2.667 | 0.021 |
| 48000 | 512 | 10.667 | 0.021 |

## Monitor lifetime

Prepare an independent instrument instance and the production mix graph on a worker. Suppress scheduled sources. Invoke the same mix_stereo implementation with the live signal before inserts, polarity, sends, pan and levels. The monitor clock advances through notes and tails, independently of the cursor. An empty track can sound, and starting, looping or republishing an arrangement never resets the monitor instance. An explicit stop invalidates the queues. On changes to the destination the consumer ends the old notes before the owner retires the graph. Changes to sound and mix settings wait for a gap between held notes.

During playback the live instrument writes a dry block. The scheduled channel sums it with the arrangement before inserts, so both drive the same compressor, sends and sidechains. When stopped, when the track has no scheduled channel or for hardware blocks above 8192 frames, the independent monitor runs its own production mix. In that case its automation follows its own clock and nonlinear effects process the two paths separately. Preparing both paths costs extra processors and possibly isolated processes. A plug-in with an instance limit may refuse monitoring.

Prepared voices rebuild at event boundaries from a bounded payload. They integrate fractional source travel across bends, applying the declared pitch range and squared volume and expression gains. At release the envelope uses the real held length. The reference oscillator places its entire fade after key-up, so the preceding samples match the held oscillator. Existing table modulation remains the offline path. Retained devices receive the existing event vocabulary, including modulation and pressure. Response depends on the patch.

## Authority

The version 1 midi.inputs read requires device.read because port identifiers and names can identify a musician. A saved route is project data. The operation tracks.set-midi-input uses normal preview, revision, undo and history rules. Only the musician enables physical devices. No recording or port activation operation is exposed.
