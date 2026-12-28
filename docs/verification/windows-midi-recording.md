# MIDI recording verification

[ADR-116](../decisions/0116-midi-recording.md) and [PR #270](https://github.com/gabrielezed/kj-daw/pull/270). Hardware, driver error, installed plug-in listening and cross-platform desktop timing are **NOT RUN**. Keep device names out of reports.

## Reproducible checks

- **PASS** e6b9c965, Linux GCC 14 Release with -O1, targeted Catch2 MIDI take tests. The simulated port at 120 BPM, 44.1 and 48 kHz and 64 and 512 frames recovered both held lengths within one tick after subtracting 145 output and 256 graph frames. One undo restored the original tracks and sources. The allocator keeps advanced IDs by design.
- Run the MIDI take and live MIDI Catch2 cases. Inspect the scalar allocation counter around capture and monitor rendering. Inspect the audio writer, fixed storage and lock-free atomic assertions separately. There is no dynamic lock tracing.
- Windows desktop verification drives a fake 48 kHz output at 480 frames, counts a bar on an empty track, holds a typing key for 50 callbacks, checks for no early commit and compares the stored duration to the tempo index. This checks callback integration independently of wall time.
- For the large-project and arrival-delay reference see the [input protocol](windows-midi-input.md). Repeat on Windows with and without capture, logging median, p99 and maximum callback time and comparing the played mark to the stored position. Distinguish output latency from event placement error.

## Owner check

1. Enable a USB keyboard in Settings > MIDI. On a new instrument track choose Audio > Count One Bar Before Recording and Record MIDI on Selected Track. Check the first beat and play short and held chords, pedal, wheel and pressure. Watch the footer. Stop with Space. Inspect the notes and controls and undo once.
2. Repeat past the last clip, on a linked clip and in Replace mode. Check the other linked placement and the notes outside the punch. Loop a pattern, hold across zero and release on the next pass.
3. Try Piano Roll typing with a native instrument and a VST3. In Step, play a chord and then an overlapping line. During MIDI recording unplug and reconnect a port, and check note releases. Make an edit during a take and try Audio > Recover MIDI as New Clip.
4. Export the result with the metronome on. Listen for a clean render without clicks. External output, program recall and clock await C and D.
