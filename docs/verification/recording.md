# Recording

AUDIO-005 ([ADR-101](../decisions/0101-recording-with-low-latency.md)) and AUDIO-007, measured on December 28, 2026 on Linux x64. No physical audio interface was available.

| Check | Result |
| --- | --- |
| Take against known samples, queue stall, full disk, device change, header repair (`kj-tests "[recording]"`) | PASS |
| Stereo take of 30 minutes at 48 kHz, every sample compared, fed about 30 times as fast as a device (`kj-tests "[recording-long]"`, not in CI) | PASS, none lost |
| Whole desktop with a simulated device and a 700-frame cable (`--verify-recording`) | PASS, 0 frames off. The measurement finds 700 when the driver reports 300 |
| Monitoring in the simulated device | PASS, out in the block that brought it |
| Punch over a take in the simulated device, with count-in ([ADR-117](../decisions/0117-punch-and-loop-recording.md)) | PASS, 0 frames off, the range is filled exactly and the replaced item is silent |
| Four passes of a one-beat loop, the last one interrupted | PASS, four takes, 0 frames off in each |
| The same loop with a limiter that delays the music | PASS, 0 frames off |
| Device lost, project closed and edits during a take | PASS, take kept |
| ALSA through PulseAudio, null sink with its monitor as input, 512 frames (`--verify-recording-device`) | PASS twice, 0 frames off. Reported 3072 frames, measured 532 and 535 |
| The same with 256 frames | FAIL. The sound server changed its delay during the run: KJ refused the third measurement, and the take was 514 frames off |
| Playback from the disk against memory, with another rate, cuts, reverse and jumps (`kj-tests "[disk]"`, December 30, also with ThreadSanitizer) | PASS, identical samples |
| 24 mono tracks of five minutes from the disk in real time, blocks of 128 frames, six starts at random places (`kj-tests "[disk-long]"`, release build, file cache emptied first, four virtual cores with a fast disk, not in CI) | PASS, no late block. Playback was ready within 5 ms, the slowest block took 1.6 of 2.7 ms |
| A take over the memory budget, played back from the disk in the simulated device (`--verify-recording`) | PASS, the recorded samples from the first frame and after a jump |
| Playback from a hard disk, and a long session on Windows | NOT RUN |
| ASIO4ALL, vendor ASIO, WASAPI, ALSA on real hardware | NOT RUN |
| Underruns while a real project plays | NOT RUN |

The PulseAudio runs show two limits. A driver can report six times the real delay, so measure before trusting it. A sound server under load can move the delay between takes, which no fixed value corrects.

## Check with an interface

Turn the speakers down, connect output 1 to input 1 and switch direct monitoring off. Then run `KJ --verify-recording-device FOLDER`. It uses the default device. Set `KJ_VERIFY_BUFFER` to a number of frames and repeat with another size. `recording-device.txt` in the folder holds the device, the reported and measured round trip, and how far each mark is off. Record the interface, driver version, system, rate and buffer with the result.
