# MIDI-IO-001 C and D verification

[Output decision](../decisions/0126-external-midi-output.md), [clock decision](../decisions/0127-midi-clock-sending.md) and [operating guide](../design/interaction-model.md).

## Evidence and limits

| Source | Check | Result |
| --- | --- | --- |
| 43b8620c | [GitHub Actions](https://github.com/gabrielezed/kj-daw/actions/runs/52489891499) Linux release, ASan/UBSan, worker, Windows core, package and VST3 | PASS |
| 43b8620c | Local Linux release, Catch2 MIDI input and output cases linked against the production libraries | PASS, 3,563 assertions across 24 cases including the 200 ms gap, song change, overload, stalled driver, unplug, reconnect, patch recall, mute, solo, offset and route change |
| 43b8620c | PowerShell documentation check and generated state verification | PASS |
| 43b8620c | Windows hardware send median, p99, maximum, ten-minute device drift, callback cost before and after, recorded placement and listening | NOT RUN |
| 43b8620c | Other desktop platforms | NOT RUN |

The simulation in `tests/unit/midi_output.cpp` uses ten minutes per rate and block size, 44.1/48 kHz, 128/512 frames, alternating ±200 µs jitter and a 100 ppm clock mismatch. Maximum calculated deadline error was under 201 µs including startup. This measures the mapping only. The driver, cable and synth are outside the simulation. Regression tests also cover a 3 ms callback delay with held scheduled and live notes, shifted queued deadlines, and an input release that matches a recent output release, including live recording. The production allocation counter brackets live collection, recording and schedule submission in `tests/unit/live_midi.cpp`. Sender threads, preparation and inventory changes are outside those scopes.

## Coverage assessment

| Dimension | Evidence |
| --- | --- |
| Desktop and devices | Settings > MIDI for local activation, timing and status. Track Instrument for project routing. Only the musician can enable a port. |
| Canonical representation, operations and reads | Track output introduced in format 35 and retained in format 36, old fixture in `tests/fixtures/lantern-crossing-v34.kj`. One replacement edit `tracks.set-midi-output`, fully read by `resources.tracks`. |
| Headless, live and MCP | Shared transaction discovery and reads. Live `midi.outputs` and `kj_midi_outputs` require device.read. Treat IDs and names as private. Headless render reports and live/MCP acknowledgements include externalMidiWarnings when relevant. |
| Transactions and history | Standard preview and commit, revision guards, undo, redo, diff, combination and project plans. |
| Observation | Revision changes, device status, activity LED and render warnings. No assertion of physical receipt. |
| Exceptions and remaining checks | Driver activation, local offset and physical performance stay local. MIDI-IO-001 and UX-008 retain Windows and listening checks. Clock enable and offset stay with the musician. |

## Clock sending coverage

The clock is a computer-local device choice. The desktop exposes Send clock and `midi.outputs` returns its boolean under `device.read`. It creates no project state, edit, transaction or history entry. Headless rendering does not send physical MIDI. The live and MCP APIs observe the setting and leave control to the musician. Each port has its own queue and sender, independent of track routing.

Clock tests compare pulse counts and deadlines against the tempo map at 44.1 and 48 kHz, 64, 128 and 512 frames and three offsets. Other fake-port cases exercise transport, pause, loops, the position limit, edits, song changes, congestion and separate devices. The live-input test compares recorded takes with and without clock. Callback allocation is measured with the existing allocation counter. A fake sink measures sender lateness in the CI log on Linux and Windows. It cannot measure a driver, cable or drum machine.

| Source | Check | Result |
| --- | --- | --- |
| 5ba1765d | [Linux release and MCP worker CI](https://github.com/gabrielezed/kj-daw/actions/runs/52604602209) | PASS |
| 5ba1765d | Linux sender, fake sink | PASS, median 149 µs, p99 346 µs, maximum 678 µs |
| 5ba1765d | Windows sender, fake sink before the high-resolution wait | PASS, median 7,868 µs, p99 15,469 µs, maximum 15,488 µs |
| 5ba1765d | Windows desktop workflow | FAIL, diagnostic file was not included in the initial job log |
| 1ea71de2 | Windows compile | FAIL, MSVC rejected a static member in a local timer class. Corrected in the following revision. |
| 2b8c6360 | Linux sender, fake sink | PASS, median 47 µs, p99 287 µs, maximum 297 µs |
| 2b8c6360 | Windows sender, fake sink with high-resolution wait | PASS, median 299 µs, p99 555 µs, maximum 563 µs |
| 2b8c6360 | Windows desktop workflow | FAIL, the settings test assumed only one output was enumerated. The following revision identifies its synthetic output explicitly. |
| dfbd6cfc | Local Linux clock tests | PASS, 1,157 assertions in 24 fake-port cases, including ten-minute tempo maps and loop edge cases |
| d5b4d7b3 | Documentation check | FAIL, `current-state.md` exceeded its budget by one word. Corrected in the following revision. |
| 5122c1fb | [CI](https://github.com/gabrielezed/kj-daw/actions/runs/52718338559), Linux release and ASan/UBSan, Windows core, desktop and VST3, MCP worker | PASS |
| 5122c1fb | Windows package CI | FAIL, the cold release build reached the 45-minute job timeout. It saved the compiler cache for the next run. |
| 5122c1fb | Sender with fake sink | PASS, Linux median 175 µs, p99 and maximum 279 µs. Windows median 294 µs, p99 590 µs and maximum 610 µs. |
| 8446f40e | Review against the rules, with new tests that failed on this revision | FAIL. Playing after the song end sent no clock. An edit that ended the song sent no FC. An edit before the first pulse lost Start. In the desktop, a seek joined only after the next interface timer, one sixteenth late. Corrected in the pull request. |
| Pull request | Linux release tests, clock cases and `kj-desktop --verify-continuity` built on Linux | PASS, 34 of 34 test programs, 32 fake-port clock cases, desktop transport with an observed port |
| 5ba1765d | Windows real driver, MIDI cables, drum machine and listening | NOT RUN |

## Owner checklist

1. Enable an output, choose a channel and adjust its offset against the click at the speakers. Compare external mixing with monitoring through KJ.
2. Hold notes on two tracks. Mute or reroute one, stop playback, then test unplug and reconnect. Check the synth for hanging notes.
3. Save a patch choice, change the synth manually, reopen and check recall. Try a conflicting patch on the same channel.
4. Arm a second track on the synth return. Calibrate round trip, record and inspect transients against the written notes. Mute the MIDI track and render.
5. Enable Send clock, set the drum machine to external sync and run it for five minutes through a tempo change, a seek and a loop. Record hardware clock jitter separately.
