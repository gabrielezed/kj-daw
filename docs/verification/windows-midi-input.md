# MIDI input on Windows

Scope is MIDI-IO-001 A, [ADR-102](../decisions/0102-live-midi-input.md). At a4b7360 hardware, listening, driver jitter, Windows callback costs and cross-platform desktop checks are **NOT RUN**. The Linux timing table in the ADR is a simulation. It excludes device latency and processor delay.

## Owner check

1. Enable a keyboard under Settings > MIDI. Check activity, restart KJ and confirm it returns. If another program owns the port, check the message and close that program.
2. On a new instrument track without clips, play soft and hard chords. Release one key, bend the others and try the pedal. Repeat with the typing keys (Ctrl+K), then switch to another window. The typing keys should release independently of USB.
3. Play and loop, change a clip while holding notes, try an insert and a send, then stop. Test native instruments and a VST3. On an audio-only track check the message.
4. Save a port and channel in Track Instrument. Disconnect while holding a note and pedal. Check silence, the saved missing name, reconnection and channel filtering.
5. Check [recording and undo](windows-midi-recording.md). Synth offset and program recall follow separately.

## Measurement protocol

Compare the same large project on 76dcbfe and the candidate. At 44.1 and 48 kHz with 128 and 512 frames collect median, p99 and maximum callback duration, underruns, and the difference between callback entry plus the event offset and message receipt. Repeat idle, playing and with a held chord. Report processor latency separately. Keep port names out of reports.

## Portable comparison

At a4b7360 a Linux GCC 14 Release build with -O1 mixed 64 tracks playing the same sustained source at 48 kHz. Each series discarded 100 blocks and measured 4,000 blocks of 128 frames with steady_clock, while the host was also compiling. Median microseconds per block were 251.7 for mix_stereo alone, 247.9 with an idle monitor and 268.2 with three held notes. The corresponding p99 values were 3029.6, 1531.8 and 1154.4. Scheduling outliers exceeded a buffer period. This measures the added call on the same binary. It cannot establish Windows deadline compliance or a speedup.

## Threaded input probe

At e9e821f on Linux, `cmake --build --preset release --target kj-midi-input-bench` built with GCC 14 and -O1. The probe runs two ordinary threads. One injects 300 alternating attacks and releases at 13,171 µs intervals per configuration. The other sleeps to the next buffer boundary, then measures receipt to callback entry plus the delivered frame offset. All 1,200 events arrived. Late callbacks explain why measured jitter can exceed the ideal mapping error in ADR-102.

| Hz | Frames | Minimum ms | Median ms | p99 ms | Maximum ms |
| --- | --- | --- | --- | --- | --- |
| 44100 | 128 | 2.891 | 2.901 | 3.492 | 14.299 |
| 44100 | 512 | 11.599 | 11.610 | 11.621 | 12.314 |
| 48000 | 128 | 2.656 | 2.667 | 4.975 | 92.057 |
| 48000 | 512 | 10.656 | 10.667 | 16.237 | 53.525 |

At 08b3dc8 the targeted Release tests for live MIDI and discovery ranges passed locally (5,568 assertions). The scalar allocation counter around monitor processing reported zero for prepared and native retained tracks. The queue asserts lock-free atomics. Source inspection located the inventory mutex only on the owner and driver management threads. There was no dynamic lock tracing. Windows device and processor timing remain unmeasured.
