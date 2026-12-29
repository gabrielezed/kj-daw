# MIDI-IO-001 C and D verification

[Decision](../decisions/0123-external-midi-output.md) and [operating guide](../design/interaction-model.md).

## Evidence and limits

| Source | Check | Result |
| --- | --- | --- |
| ae80d39e | Linux release, isolated Catch2 output cases | PASS, 74 assertions including track cancellation and a 200 ms callback gap |
| ae80d39e | GitHub Actions Linux release | PASS |
| 2abdb47f | GitHub Actions worker | PASS |
| 4e04ea25 | Windows desktop compilation after renaming the recording destination conflict | PASS, test gate separate |
| 4e04ea25 | Linux release | FAIL, 31/32 workflows passed. Routing workflow still expected 147 commands. |
| 2abdb47f | Real hardware, Windows send median, p99, maximum, ten-minute device drift, callback cost before and after | NOT RUN |
| 2abdb47f | Other desktop platforms and MIDI clock | NOT RUN |

The simulation in `tests/unit/midi_output.cpp` uses ten minutes per rate and block size, 44.1/48 kHz, 128/512 frames, alternating ±200 µs jitter and a 100 ppm clock mismatch. Maximum calculated deadline error was under 201 µs including startup. This measures the mapping only. The driver, cable and synth are outside the simulation. The production allocation counter brackets live collection, recording and schedule submission in `tests/unit/live_midi.cpp`. Sender threads, preparation and inventory changes are outside those scopes.

## Coverage assessment

| Dimension | Evidence |
| --- | --- |
| Desktop and devices | Settings > MIDI for local activation, timing and status. Track Instrument for project routing. Only the musician can enable a port. |
| Canonical representation, operations and reads | Track output in format 35, old fixture in `tests/fixtures/lantern-crossing-v34.kj`. One replacement edit `tracks.set-midi-output`, fully read by `resources.tracks`. |
| Headless, live and MCP | Shared transaction discovery and reads. Live `midi.outputs` and `kj_midi_outputs` require device.read. Treat IDs and names as private. Headless render reports and live/MCP acknowledgements include externalMidiWarnings when relevant. |
| Transactions and history | Standard preview and commit, revision guards, undo, redo, diff, combination and project plans. |
| Observation | Revision changes, device status, activity LED and render warnings. No assertion of physical receipt. |
| Exceptions and remaining checks | Driver activation, local offset and physical performance stay local. MIDI-IO-001 and UX-008 retain Windows and listening checks. Clock sending waits for C to merge. |

## Owner checklist

1. Enable an output, choose a channel and adjust its offset against the click at the speakers. Compare external mixing with monitoring through KJ.
2. Hold notes on two tracks. Mute or reroute one, stop playback, then test unplug and reconnect. Check the synth for hanging notes.
3. Save a patch choice, change the synth manually, reopen and check recall. Try a conflicting patch on the same channel.
4. Arm a second track on the synth return. Calibrate round trip, record and inspect transients against the written notes. Mute the MIDI track and render.
5. After D, run a drum machine for five minutes through a tempo change, a seek and a loop. Record clock jitter separately.
