# ADR-126 | External MIDI output

Proposed for MIDI-IO-001 C, [#170](https://github.com/gabrielezed/kj-daw/issues/170).

## Routing

A track can play an external part, an internal instrument or both. An output is a track property because a provider would replace the internal instrument and make an external-only track depend on an installed plug-in. Format 35 preserves the endpoint identifier and display name, channel 1–16 and optional bank MSB, bank LSB and program. Patch numbers are 0–127, in transmission order CC 0, CC 32, Program Change. Each can be omitted independently. Device activation and offset stay on this computer. Reconnection requires the same identifier. Names are private.

Program recall is independent of clip content. Two patches on a shared channel cannot coexist. Warn and use project order, with later messages taking effect. Use separate channels for independent sustain, pitch bend or repeated voices. On an old-style MIDI cable there is no track identity on a note-off. The receiving synth determines which of two identical keys ends.

## Timing and discontinuities

ADR-031 delays the sound rendered at frame F by the compensated path length. Add the interface output latency and the signed offset at the output, in milliseconds. Use the same steady clock as the live input timestamps. Advance an unrounded prediction by the duration of each audio block and correct one sixteenth of its phase error at each observation. For a constant error in block duration the remaining error tends to fifteen times that difference, independent of song length. A gap larger than a block or 2 ms, whichever is greater, reanchors immediately. Smoothing a 200 ms gap would make the first deadline 187.5 ms early. See the [fake device checks](../verification/midi-output.md).

Prepare an external sequence on the same tempo index and source occurrences as playback. Use the note feed of ADR-089 and the control interpolation of ADR-058. Read ahead by the part of the negative offset that exceeds compensation and device latency, bounded at 250 ms. Keep elapsed time continuous through wraps without advancing the transport. An event already due at playback start or a jump goes out as soon as possible. Live input bypasses scheduled traffic. Chase each control from its indexed predecessor on a jump. A timed release at the seam precedes the next loop.

## Sending and recovery

The audio producer uses preallocated queues. Each open port owns a worker. The driver is called only there because a blocking send or a locked driver queue cannot run in an audio callback. One immediate queue and ordered per-route queues (512 entries each, 64 active routes per port) allow a new live attack to bypass future events. Cancellation changes an epoch even if no queue space remains. The worker counts sent attacks by route, channel and key. It sends counted releases, leaving shared channel state alone while another route owns it. Separate live and sequenced ledgers keep one from consuming the other’s release. The last owner releases pedals and centres bend. The ledger records calls that returned. Win32 MIDI cannot confirm receipt by a disconnected synthesizer.

Mute or reroute retires just the affected route. Content fingerprints distinguish edited notes across schedule replacement. Device changes, stop and seek invalidate pending messages. A blocked driver cannot be forced to complete a release. Unplugging the cable can require the synth's own panic button. An exact recent-message filter mitigates echo while preserving the release of an accepted input attack. A device clock discontinuity shifts pending deadlines without releasing sounding notes or recalling patches. Disable hardware Thru for longer or modified echoes.

## Recording and render

Use ADR-101 on a second track. For direct monitoring, a transient heard with the audio output reaches the capture input after both device latencies. Subtract the measured round trip and compensation once, just as for other inputs. Software monitoring adds another path, so tune for the chosen path and verify recorded placement separately. No audio overlap proves that it is the synth return. Explicitly mute the MIDI track or remove the output from a layered track. Offline rendering never opens a MIDI device.

Revisit the timing filter and wait strategy with measured Windows jitter, and the echo window with representative USB gear. Incoming clock remains ignored. Clock sending is a separate increment.

## Song versions

With ADR-122 the previous version can continue rendering audio during preparation and the 20 ms fade. MIDI has no equivalent crossfade. Retire its publication serial when the version changes, release its keys and suppress every block of that serial or earlier, including the overlapped part. Start the new route at the first processing block of the replacement, with the offset of that block inside the callback, bank and controller chase. Notes already underway in the replacement wait for the next attack. A fake port exercises both serials in one callback.
