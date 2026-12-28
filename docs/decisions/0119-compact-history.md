# ADR-119 | A compact history in one append-only file

Status: proposed for HISTORY-005. The owner asked for a light architecture that does not fill the musician's disk. Replaces the object files of [ADR-032](0032-checkpoints-and-variants.md); identities, variants and media rules stay.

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
- **Append only.** A frame has a kind, the SHA-256 of its uncompressed content, the frame it is based on, both sizes and a checksum of the header. A document is a patch against the state before it, or complete when it is the 50th in a row or the patch would not be smaller than half of a complete copy.
- **Identity does not change.** The SHA-256 of the uncompressed bytes stays the name of a document and of a checkpoint. API, live protocol and MCP see no difference. Every read verifies it.
- **Order of writing.** Media, frame, flush, then the variants file as today. A torn last frame after a crash is cut off at the next writable open. A damaged frame in the middle loses only what is based on it, and KJ names what it cannot open.
- **Forgetting.** Thinning an automatic moment keeps its small record, so ancestry stays whole, and drops its document. Undo steps that no save lists are dropped too. When more than half of the file is unused, KJ writes a new one beside it on a worker, verifies every kept identity and replaces the old one. The limit of 4,096 checkpoints counts moments that still hold music.
- **Audio stays outside** in `.kj-assets`, one file per recording.
- **Zstandard** is vendored at a fixed version under its BSD license.

**Migration.** The first save with this version packs the present objects, verifies each one and replaces the variants file with `KJ-VARIANTS 2`. The old objects move to a folder beside the history, which KJ offers to delete once the new history has been reopened. An earlier KJ refuses the new file and leaves it unchanged. The project file still opens there.

**Alternatives.** Embedding Git brings a tool for text files and repositories inside projects. SQLite gives transactions and one file, but not patches, and is a larger dependency for a store with one writer. Line differences need no library, but are over four times larger with plug-in states. An operation log depends on replay with the same providers.

**Consequences.** The project text file stays readable and is not compressed. Copying a project still needs its folders. File synchronizers that alter WAV files break the media check: the shared copy of a test project had every recording changed by 5,766 added bytes, and KJ refused them. Keeping media as they are is outside this record.

**Evidence to produce.** A crash at every write step, a truncated and an altered pack, migration of a history with variants and undo, 4,096 moments, a document of 16 MB with plug-in states, and size and time in a real session.
