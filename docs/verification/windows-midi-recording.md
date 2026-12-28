# MIDI recording verification

[ADR-106](../decisions/0106-midi-recording.md) and [PR #270](https://github.com/gabrielezed/kj-daw/pull/270). Hardware, driver error, installed plug-in listening and cross-platform desktop timing are **NOT RUN**. Keep device names out of reports.

## Reproducible checks

- **PASS** d0ff1989, Linux GCC 14 Release with -O1, targeted Catch2 MIDI take and live input tests (3,429 assertions across 17 cases). The simulated port at 120 BPM, 44.1 and 48 kHz and 64 and 512 frames recovered both held lengths within one tick after subtracting 145 output and 256 graph frames. One undo restored the original tracks and sources. The allocator keeps advanced IDs by design.
- At d0ff1989 the scalar allocation counter around capture and monitor rendering reported zero. Source inspection covered the audio writer, fixed storage and lock-free atomic assertions. There is no dynamic lock tracing.
- Windows desktop verification drives a fake 48 kHz output at 480 frames, counts a bar on an empty track, holds a typing key for 50 callbacks, checks for no early commit and compares the stored duration to the tempo index. This checks callback integration independently of wall time.
- For the large-project and arrival-delay reference see the [input protocol](windows-midi-input.md). Repeat on Windows with and without capture, logging median, p99 and maximum callback time and comparing the played mark to the stored position. Distinguish output latency from event placement error.

## Linux simulation at d0ff1989

Three paired runs at 48 kHz, 128 frames, 64 tracks, a monitored triad and one CC per block, same binary. Discard 100 blocks then time 4,000 with a monotonic clock. The median of block medians was 152.74 µs with capture off and 152.78 µs with capture on. The median p99 was 1,139.24 µs off and 860.67 µs on. Scheduling outliers exceeded a period. This measures the mixer and live monitor and cannot establish a speedup or a Windows deadline. All three PCM comparisons were byte-identical.

The two-thread `kj-midi-input-bench` probe delivered 300 events per setting. Arrival to the monitor buffer in milliseconds excludes the driver, hardware and compensation. The p99 spread reflects host scheduling as well as mapping error.

| Hz | Frames | Minimum | Median | p99 | Maximum |
| --- | --- | --- | --- | --- | --- |
| 44100 | 128 | 2.891 | 2.903 | 7.146 | 13.089 |
| 44100 | 512 | 11.599 | 11.610 | 12.543 | 13.775 |
| 48000 | 128 | 2.656 | 2.666 | 5.494 | 8.066 |
| 48000 | 512 | 10.656 | 10.667 | 10.823 | 12.165 |

## Owner check

1. Enable a USB keyboard in Settings > MIDI. On a new instrument track choose Audio > Count One Bar Before Recording and Record MIDI on Selected Track. Check the first beat and play short and held chords, pedal, wheel and pressure. Watch the footer. Stop with Space. Inspect the notes and controls and undo once.
2. Repeat past the last clip, on a linked clip and in Replace mode. Check the other linked placement and the notes outside the punch. Loop a pattern, hold across zero and release on the next pass.
3. Try Piano Roll typing with a native instrument and a VST3. In Step, play a chord and then an overlapping line. During MIDI recording unplug and reconnect a port, and check note releases. Make an edit during a take and try Audio > Recover MIDI as New Clip.
4. Export the result with the metronome on. Listen for a clean render without clicks. External output, program recall and clock await C and D.
