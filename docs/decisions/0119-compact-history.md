# ADR-119 | A compact history in one append-only file

Status: in development under HISTORY-005. KJ writes the pack, converts older histories and forgets unused undo steps and the music of old moments ([ADR-138](0138-moments-that-kj-keeps.md)). The owner asked for a light architecture that does not fill the musician's disk. Replaces the object files of [ADR-032](0032-checkpoints-and-variants.md); identities, variants and media rules stay.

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
- **Append only.** A frame has a kind, the SHA-256 of its uncompressed content, the document it is based on, both sizes and checksums of the stored bytes and of the header. The last frame of a content counts, so storing a damaged document again repairs it and what is based on it. A document is a patch against its parent checkpoint or the document stored last, whichever is smaller, or complete when it is the 50th in a row or the patch would not be smaller than half of a complete copy.
- **Identity does not change.** The SHA-256 of the uncompressed bytes stays the name of a document and of a checkpoint. API, live protocol and MCP see no difference. Every read verifies it.
- **Order of writing.** Media, frame, flush, then the variants file as today. The first checkpoint is preceded by variants without heads. When a step fails, KJ cuts off what it appended. Opening never writes: a torn last frame after a crash is ignored, and the next save writes over it. A damaged frame in the middle loses only what is based on it, and KJ names what it cannot open.
- **Forgetting.** Thinning an automatic moment keeps its small record, so ancestry stays whole, and drops its document. Undo steps that the last save does not list are dropped too. When a file over 1 MB is more than half unused after a save, a worker writes `music.new` beside it and verifies every kept identity. The next change of the history adds what came meanwhile and moves the new file into place. A damaged pack is never rewritten. The limit of 4,096 checkpoints counts moments that still hold music.
- **Audio stays outside** in `.kj-assets`, one file per recording.
- **Zstandard** 1.6.0 is built from its release archive, pinned by SHA-256, under its BSD license. `HistoryPack` in `kj_persistence` is the only user.

**Migration.** Reading an older history changes nothing. The first save, checkpoint or change of variant packs its checkpoints with their documents in a new file, reads each one back from the disk against its SHA-256, moves the file into place and replaces the variants file with `KJ-VARIANTS 2`, which is the step that counts. The save also writes the undo steps to the pack and lists them in `KJ-UNDO 2`. Then the old objects and checkpoints move to `before-conversion` in the history folder. In a later session, a save starts a worker that reads every version from the pack again, and only then KJ deletes that folder. When a document was already damaged, the folder stays. A project that had undo steps and no versions keeps no copy, because the save has just replaced them. An earlier KJ refuses the new files and leaves the versions unchanged. The project file still opens there, and undo steps that it saves as separate files stay readable here.

**Alternatives.** Embedding Git brings a tool for text files and repositories inside projects. SQLite gives transactions and one file, but not patches, and is a larger dependency for a store with one writer. Line differences need no library, but are over four times larger with plug-in states. An operation log depends on replay with the same providers.

**Consequences.** The project text file stays readable and is not compressed. Copying a project still needs its folders. File synchronizers that alter WAV files break the media check: the shared copy of a test project had every recording changed by 5,766 added bytes, and KJ refused them. Keeping media as they are is outside this record.

**Evidence.** [Pack tests](../../tests/unit/history_pack.cpp) cut the file at each byte of its last write and change every byte of a small pack: older or independent documents stay exact, and the others are refused. Measured on Linux with a release build and simulated states, flush included:

| Series | Complete documents | Pack | Storing one, median | Slowest read |
| --- | --- | --- | --- | --- |
| 401 states of 22 kB | 8.9 MB | 0.10 MB | 0.9 ms | 1.2 ms |
| 121 states of 1.25 MB, 12 plug-ins of 100 kB | 151 MB | 2.8 MB | 17 ms | 10 ms |
| 55 states of 16.4 MB, 40 plug-ins of 400 kB | 904 MB | 25 MB | 168 ms | 146 ms |

[History tests](../../tests/integration/history_faults.cpp) keep a copy of the files after each step of a first checkpoint, a later one, a save of undo steps, a new variant, the forgetting of undo steps and the conversion of a [history of the old layout](../../tests/fixtures/history-v1), also with the append cut short, and open each copy: earlier versions are exact and work goes on. They also let each step fail.

With the storage of KJ on Linux and a project of 6.5 kB, 1,000 checkpoints take 0.5 MB on disk instead of 12 MB, and one takes 3 ms instead of 12. Converting them took 1.1 s. At the limit of 4,096 the history takes 1.8 MB, opens in 0.15 s and answers later reads in 6 ms.

**Evidence to produce.** Size and time in a real session with real plug-in states.
