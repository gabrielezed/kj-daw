# ADR-119 | A compact history in one append-only file

Status: in development under HISTORY-005. The pack file exists and is tested on its own; KJ does not write one yet. The owner asked for a light architecture that does not fill the musician's disk. Replaces the object files of [ADR-032](0032-checkpoints-and-variants.md); identities, variants and media rules stay.

**Context.** Every checkpoint and every saved undo step is a complete, uncompressed document in its own file. A save can write up to 64 of them and nothing is ever removed. Automatic moments ([specification](../specifications/19-variants-and-history.md#history)) would multiply this.

Measured with a release build: 400 random edits (velocity, gain, pan, removed notes) applied by `kj-headless` to a project with 3,679 notes and a document of 110 kB, storing every state. The second column adds 12 simulated plug-in states of 100 kB that do not compress, over 121 states.

| Storage | Notes, 401 states | With plug-ins, 121 states |
| --- | --- | --- |
| Complete documents, as today | 44 MB | 308 MB |
| Each document compressed with Zstandard | 9.2 MB | 160 MB |
| Shared blocks of about 64 notes, compressed | 1.3 MB | 17 MB |
| Line differences without a library, compressed complete copies | 0.36 MB | 17 MB |
| **Zstandard patches against the previous state, one complete copy in 50** | **0.30 MB** | **4.0 MB** |

Reading the 50th state of a series took 2 ms and 22 ms. The random edits are not real work, and real plug-in states vary. The ratios are a reason to choose, not a promise.

**Decision.**

- **One file, `music.pack`, in the history folder.** It holds documents, checkpoint records and undo steps. Small separate files would each fill at least one disk block: the same patches in 401 files took 1.8 MB.
- **Append only.** A frame has a kind, the SHA-256 of its uncompressed content, the document it is based on, both sizes and checksums of the stored bytes and of the header. The last frame of a content counts, so storing a damaged document again repairs it and what is based on it. A document is a patch against the state before it, or complete when it is the 50th in a row or the patch would not be smaller than half of a complete copy.
- **Identity does not change.** The SHA-256 of the uncompressed bytes stays the name of a document and of a checkpoint. API, live protocol and MCP see no difference. Every read verifies it.
- **Order of writing.** Media, frame, flush, then the variants file as today. Opening never writes: a torn last frame after a crash is ignored, and the next save writes over it. A damaged frame in the middle loses only what is based on it, and KJ names what it cannot open.
- **Forgetting.** Thinning an automatic moment keeps its small record, so ancestry stays whole, and drops its document. Undo steps that no save lists are dropped too. When more than half of the file is unused, KJ writes a new one beside it on a worker, verifies every kept identity and replaces the old one. The limit of 4,096 checkpoints counts moments that still hold music.
- **Audio stays outside** in `.kj-assets`, one file per recording.
- **Zstandard** 1.6.0 is built from its release archive, pinned by SHA-256, under its BSD license. `HistoryPack` in `kj_persistence` is the only user.

**Migration.** The first save with this version packs the present objects, verifies each one and replaces the variants file with `KJ-VARIANTS 2`. The old objects move to a folder beside the history, which KJ offers to delete once the new history has been reopened. An earlier KJ refuses the new file and leaves it unchanged. The project file still opens there.

**Alternatives.** Embedding Git brings a tool for text files and repositories inside projects. SQLite gives transactions and one file, but not patches, and is a larger dependency for a store with one writer. Line differences need no library, but are over four times larger with plug-in states. An operation log depends on replay with the same providers.

**Consequences.** The project text file stays readable and is not compressed. Copying a project still needs its folders. File synchronizers that alter WAV files break the media check: the shared copy of a test project had every recording changed by 5,766 added bytes, and KJ refused them. Keeping media as they are is outside this record.

**Evidence.** [Pack tests](../../tests/unit/history_pack.cpp) cut the file at each byte of its last write and change every byte of a small pack: older or independent documents stay exact, and the others are refused. Measured on Linux with a release build and simulated states, flush included:

| Series | Complete documents | Pack | Storing one, median | Slowest read |
| --- | --- | --- | --- | --- |
| 401 states of 22 kB | 8.9 MB | 0.10 MB | 0.9 ms | 1.2 ms |
| 121 states of 1.25 MB, 12 plug-ins of 100 kB | 151 MB | 2.8 MB | 17 ms | 10 ms |
| 55 states of 16.4 MB, 40 plug-ins of 400 kB | 904 MB | 25 MB | 168 ms | 146 ms |

**Evidence to produce.** A crash at every write step of a save, migration of a history with variants and undo, 4,096 moments, and size and time in a real session.
