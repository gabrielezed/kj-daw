# ADR-130 | Playback from the disk

Status: proposed, implemented for the long sessions of #197 (AUDIO-010). Extends [ADR-090](0090-one-copy-of-each-recording.md) and [ADR-101](0101-recording-with-low-latency.md).

**Context.** ADR-090 keeps recordings in memory, within half of the physical memory. A session above that opened without some of them, and a take that no longer fit could not join the project. The audio callback may not wait for a disk, and every analysis reads contiguous floats.

**Decision.**

- **Memory first, then the disk.** Recordings stay in memory while the budget has room. The others keep their decoded samples in a temporary file. When a project opens, its order decides, so the same recordings always stay in memory. Nobody has to choose, and the project file knows nothing about it.
- **A decoded copy and not the project's own file.** The project file may be 24-bit, and another program may move or shorten it. The copy costs 4 bytes per sample on the disk. The system frees it when KJ closes or crashes. It goes to `/var/tmp` on Linux, because `/tmp` is often in memory, and to the temporary folder on Windows. `TMPDIR` or `TEMP` chooses another disk. KJ leaves 1 GiB free there and otherwise reports `resource_limit`.
- **Renders and analyses read the mapped file.** They may wait, so their code and their results do not change.
- **The audio callback reads blocks.** `DiskReader` has one thread that keeps the next four seconds of each plan in memory, in blocks of 65,536 frames, nearest first and at most 512 MiB. The callback finds a block through an atomic pointer. A block is withdrawn first and freed only once no callback can still hold it. Plans share the blocks of a recording, so an edit while the song plays reads nothing again.
- **Playback waits only at its start.** After Play, a jump or a loaded project, the playhead holds until half a second of sound is there, for five seconds at most. A take starts after that, so its placement does not change. Later nothing waits: a block that is late is silent, the playhead goes on, and KJ says that the disk was too slow. A loop reads its beginning before it wraps.
- **Instruments and effects hold their audio.** They read any part of it at any moment, so a bound recording gets a copy in memory, up to 256 MiB.

**Alternatives.** Reading the mapping in the callback is simpler, but a page that is not in memory stops the audio. Streaming every recording would treat small projects worse than today. A choice per recording would be one more thing to manage.

**Consequences.** The peak cache stays in memory, about 6% of the samples, and may go past the budget by a quarter. The blocks come on top. Opening a long session writes its decoded copy, so it takes longer and needs the space. Stretched items still hold their result in memory, and 32-bit integer files still stay whole there. One recording is still at most 2 GiB: 93 minutes in stereo at 48 kHz.

**Evidence.** `tests/unit/disk_playback.cpp`, `tests/unit/assets.cpp`, `tests/desktop/RecordingVerification.cpp` and [the verification record](../verification/recording.md).
