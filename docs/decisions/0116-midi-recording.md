# ADR-116 | MIDI takes on the playback clock

Proposed for MIDI-IO-001 B ([#170](https://github.com/gabrielezed/kj-daw/issues/170), [#253](https://github.com/gabrielezed/kj-daw/issues/253)). Extends [live input](0102-live-midi-input.md) and [audio recording](0101-recording-with-low-latency.md).

## Clock and ownership

The selected instrument already receives typing and hardware events through one audio-thread key ledger. Record the accepted events there. The pedal extends each note until its source releases it. Also retain CC64 for export and control playback. Repeated pitches pair by occurrence. Port reset closes its held notes. Channel filtering happens before capture. The source format combines channels into one stream per control.

For each advance of the audio graph accumulate the rendered frames, including compensation warm-up. Subtract the time since message arrival in frames, the reported output latency and the graph delay. The monitor's extra buffer affects what is heard and never enters that sum. Clamp early attacks to the punch point. Convert absolute frames through the take's tempo index after Stop. At 120 BPM the target for a regular simulated callback is one tick (0.521 ms) per endpoint at 44.1 and 48 kHz. Driver delay errors and callback jitter add directly to that tolerance. No physical timing claim follows from simulated input.

The control thread allocates 262,144 entries before play and protects the writer through the same handover as audio recording. A single audio writer publishes immutable prefixes with lock-free atomics. A full buffer stops the take with a warning. Stop gives the next callback a chance to drain events through the stop timestamp, closes open notes there and resets the queues. If the device disappears or no callback arrives within 500 ms, keep the published prefix. The UI paints a four-second strip. Its refresh rate never sets the times.

Use the existing extended playback plan on empty tracks and past the last clip. Count-in uses one bar at the starting meter and instantaneous tempo. Round its leading silence up to align the downbeat with a device block. The cursor and take wait. This option also works for audio recording. Count and metronome clicks go directly to desktop output after the mix. A pattern repeats the beat map at its chosen tempo.

## Placement

- Arrangement recording uses the clip with the latest start covering the punch point, including its end. Make a linked clip unique before editing it. Extend it if needed or create a new clip when there is no match.
- A pattern starts recording at zero. Use the first lane for the selected track or add one. This is a source edit shared by all uses of the pattern lane. Split held notes at each wrap, retrigger at zero and merge passes. For equal control ticks the latest sample wins.
- Add keeps existing notes. Replace punches out the covered interval of that destination and retains portions of notes on either side. The first incomplete loop replaces only its played prefix. An empty take changes nothing.
- Preserve linear interpolation, reduce exactly collinear samples and hold pedal switches to the preceding tick. Split long lanes into public range edits. Keep the prefix that fits the creation and project control budgets and report omissions. If the destination cannot be edited safely, keep the performance in memory for explicit recovery as a new clip. Close asks before discarding it. Crash recovery of MIDI is outside this increment.
- Commit once against the start revision using public operations. A changed project ends capture. Never rebase a destructive punch automatically. The musician can recover on another track.
- Step is independent. Overlapping attacks within 75 ms of the first attack share the step. The first later attack advances even if earlier fingers are down. Releasing every key ends the group immediately. This favors legato lines while allowing a slightly spread chord.

## Evidence

See [verification](../verification/windows-midi-recording.md), the [API matrix](../engineering/api-coverage.md) and the coverage assessment in [PR #270](https://github.com/gabrielezed/kj-daw/pull/270).
