# ADR-090 | One copy of each recording in memory

Status: proposed, implemented for AUDIO-006 (#230).

**Context.** A band recorded in multitrack could not be mixed to the end. KJ kept every recording twice, as its file and as float samples, within 2 GiB for the process, and an export refused a project with more than 256 MiB of audio. Twenty-four mono tracks of three minutes at 24 bits and 48 kHz take 1.4 GiB that way. An export reads the audio that the open project already holds, so its own limit protected nothing.

**Decision.**

- **The samples are the only copy.** KJ keeps the decoded floats and what the file holds besides its samples: header, other chunks and padding. `AudioAssetContent::encoded()` builds the original file from them when it is written. A float holds every integer of up to 24 bits exactly, so the file comes back byte for byte. 32-bit integer files do not fit in a float and stay whole. Publication still checks the digest of what it wrote.
- **The budget follows the computer.** Recordings of all open projects and their history may take half of the physical memory, and never less than 2 GiB. It counts samples, the rest of the file and the peak cache. This replaces the fixed budget of [ADR-026](0026-desktop-audio-import.md).
- **Exports have no limit of their own.** Render to Audio is refused before it starts when its result would not fit in the budget beside the project, or in one WAV file.
- **A session over the budget opens in part.** [ADR-130](0130-playback-from-the-disk.md) replaces this: the rest plays from the disk. Recordings load in project order until the budget is full, so that the same ones always load. The others keep their metadata with the state `resource_limit`, and an export that needs them is refused with the memory needed and the memory available.
- **Loading uses up to four threads**, one recording each. SHA-256 uses the processor instructions for it where they exist, because hashing took most of the time to open a session.
- **512 effects in a project**, instead of 128 ([ADR-024](0024-serial-routing.md)). The limit of eight in one chain stays.

**Alternatives.** Keeping the file and decoding while playing would save a quarter more memory at 24 bits, but the audio callback and every analysis read contiguous floats. Reading from the disk during playback has no such bound. It needs its own design, because the callback may not wait for a disk, and one copy in memory is enough for a full session on a 16 GB computer.

**Consequences.** `encoded()` allocates a whole file, so only publication calls it. Readers of other chunks use `container()`. A build before this one refuses a project with more than 128 effects, and may open a large session without some recordings.

**Evidence.** `tests/unit/assets.cpp` rebuilds files with every 8, 16 and 24-bit value, floats, odd sizes and other chunks, compares both SHA-256 implementations and opens a session over its budget. Measured in a Linux release build with four cores: 60 mono tracks of five minutes at 24 bits and 48 kHz open in 3 s with their files in the system cache, and import, save, reopen and export with at most 3.7 GB of memory.
