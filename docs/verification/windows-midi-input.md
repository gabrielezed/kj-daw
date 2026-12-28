# MIDI input on Windows

Scope is MIDI-IO-001 A, [ADR-101](../decisions/0101-live-midi-input.md). At a4b7360 hardware, listening, driver jitter, Windows callback costs and cross-platform desktop checks are **NOT RUN**. The Linux timing table in the ADR is a simulation. It excludes device latency and processor delay.

## Owner check

1. Enable a keyboard under Settings > MIDI. Check activity, restart KJ and confirm it returns. If another program owns the port, check the message and close that program.
2. On a new instrument track without clips, play soft and hard chords. Release one key, bend the others and try the pedal. Repeat with the Piano Roll typing keys, then click away. The typing keys should release independently of USB.
3. Play and loop, change a clip while holding notes, try an insert and a send, then stop. Test native instruments and a VST3. On an audio-only track check the message.
4. Save a port and channel in Track Instrument. Disconnect while holding a note and pedal. Check silence, the saved missing name, reconnection and channel filtering.
5. Recording and undo, synth offset and program recall belong to later increments.

## Measurement protocol

Compare the same large project on 76dcbfe and the candidate. At 44.1 and 48 kHz with 128 and 512 frames collect median, p99 and maximum callback duration, underruns, and the difference between callback entry plus the event offset and message receipt. Repeat idle, playing and with a held chord. Report processor latency separately. Keep port names out of reports.

## Portable comparison

At a4b7360 a Linux GCC 14 Release build with -O1 mixed 64 tracks playing the same sustained source at 48 kHz. Each series discarded 100 blocks and measured 4,000 blocks of 128 frames with steady_clock, while the host was also compiling. Median microseconds per block were 251.7 for mix_stereo alone, 247.9 with an idle monitor and 268.2 with three held notes. The corresponding p99 values were 3029.6, 1531.8 and 1154.4. Scheduling outliers exceeded a buffer period. This measures the added call on the same binary. It cannot establish Windows deadline compliance or a speedup.
