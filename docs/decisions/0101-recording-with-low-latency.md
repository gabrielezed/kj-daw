# ADR-101 | Recording, monitoring and what latency means in KJ

Status: proposed, implemented for #197 (AUDIO-005). Uses [ADR-033](0033-audio-device-systems.md), [ADR-031](0031-serial-compensation-proposal.md) and [ADR-081](0081-autosave.md).

**Context.** Two delays matter. The *monitoring* delay is what a musician hears between playing and hearing it back. The *placement* error is how far a finished take lies from the sound it answers. A smaller buffer reduces the first. The second is a calculation, and can be zero at any buffer size.

**Decision.**

- **One callback for input and output.** The input that arrives with an output block is processed in that block. A second thread between them would cost one more buffer.
- **The callback only copies.** `TakeRecorder` takes the samples through a fixed queue without locks, ten seconds long, and one worker writes 32-bit float WAV files. When the disk stalls for longer, silence replaces the lost audio, so everything after it stays in time, and KJ says how much is missing. A stopped device, a full disk or a closed project keep everything up to that moment.
- **Placement.** A sample that arrives with output frame `f` belongs at `f` minus the plug-in compensation, minus the round trip, minus an offset set by hand. After a stop the recorder keeps the frames that are still on their way.
- **The round trip is measured when a cable allows it.** Drivers report what they know, and many leave converters out. `LatencyProbe` plays three bursts of a maximum length sequence and finds them by correlation. The value is stored on this computer for one device, rate and buffer. When the bursts disagree by more than two frames, nothing is stored.
- **Monitoring is a plan of its own.** The monitored tracks run through their effects in a small second plan, apart from the arrangement and its compensation. Each track may add 2 ms. Effects that need more, such as a limiter with look-ahead, are left out of monitoring only, and recordings are always dry. Tracks never wait for each other.
- **A take is one undo step.** It becomes an audio asset and an item. What lies under it on the same track is split at the edges and muted, never removed.
- **Files stay until a saved project holds them.** Each KJ writes into a locked folder of its own beside the recovery copies. After a crash, the next start repairs the headers and offers the files.
- **Project and computer.** The project holds the input numbers, arming and monitoring of a track (`tracks.set-input`, format 31). The device, its delay and the metronome belong to this computer. KJ opens inputs only when a musician arms, monitors, records or chooses an input, never because a project was opened.
- **Only the musician starts a recording.** Agents read and set the inputs of a track, and read the state of a take. A recording that an agent starts needs a permission of its own (AUDIO-009).
- **One device.** KJ opens the input that belongs to the output. Two devices have two clocks, and their drift is not corrected (AUDIO-008).

**Techniques considered.**

| Source | Technique | In KJ |
| --- | --- | --- |
| Letz, Fober and Orlarey, jackdmp | Synchronous against asynchronous activation | One callback, no added buffer |
| [Bencina, Time waits for nothing](http://www.rossbencina.com/code/real-time-audio-programming-101-time-waits-for-nothing) | Lock-free queues and preallocation | No lock, allocation or file access in the callback |
| Battenberg and Avižienis, DAFx 2011 | Partitioned convolution under a deadline | The IR Loader already has no delay |
| Holters, DAFx 2019 | Antiderivative antialiasing with state | The Distortion delays 56 to 63 frames, so the budget is 2 ms and not zero |
| Adriaensen, delay-locked loops for audio clocks | Clock filter and adaptive resampling | Left for AUDIO-008 |

**Consequences.** The delay that a musician hears is the round trip of the device plus at most 2 ms. ASIO with a small buffer gives the least. WASAPI shared gives more. A take that does not fit in memory plays from the disk ([ADR-130](0130-playback-from-the-disk.md)). Punch and loop takes are [ADR-117](0117-punch-and-loop-recording.md).

**Evidence.** `tests/unit/recording.cpp`, `tests/desktop/RecordingVerification.cpp` and [the verification record](../verification/recording.md).
