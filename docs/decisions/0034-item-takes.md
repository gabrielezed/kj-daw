# ADR-034 | Item takes, take gain and normalization

Status: phases 1 and 2 implemented on `claude/project-thread-olyh7a` for AUDIO-002, with the owner's approval of December 19, 2026 to queue the take layer.

**Owner question.** When audio items are split, should KJ decide internally when an item becomes an entity of its own? Advanced features such as REAPER's item normalization, leveling and item FX chains need a place to live.

**Context.** A KJ audio item (`AudioRegion`) is already its own entity. It points non-destructively into an immutable asset through `offset` and `frames`, and carries gain, mute, reverse, colour, fades and a group. Split copies the whole item, so both pieces are independent and share the asset. Each asset already keeps an exact multi-resolution peak and RMS cache (`AudioAssetContent::summarize`), so analysing a piece never rereads or recomputes the file. Nothing needs to "detach" an item; what is missing is a layer between the item and its source for per-source processing.

**Decision.** Introduce the take as that layer, in phases.

- Phase 1 (this change, format 15): each item has one implicit take whose state is the asset window and a `take_gain` in centi-dB, applied before the item gain. Normalize Item sets `take_gain` so the item's own sample peak reaches 0 dBFS, computed from the asset peak cache over the item's window only. The file is never modified. The range is −60.01 dB to +60 dB so quiet recordings can reach full scale; the item gain keeps its mixer range. The edit API gains `audio-regions.set-take-gain`.
- Phase 2 (format 16): several takes per item for recording passes and comping. The item's `asset`, `offset` and `take_gain` remain the active take, so playback, glue and analysis are unchanged; `takes` holds the alternates (asset, offset, gain) and `take` the active position. Alternates share the item's length and sample rate. Split and trim shift every take's offset together, so comping is: split the item, then pick a take per piece. Commands `AddTake`, `SelectTake`, `RemoveTake` (or crop to the active take). Files of format 15 load with no alternates.
- Phase 3: a per-take processor chain, processed in real time before the item gain and fades, using the existing insert and compensation machinery. Glue and a future "apply take FX" render it into a new asset and keep the original for undo.
- Loudness normalization (LUFS) can be added to phase 1 by extending the asset cache with a K-weighted energy level; peak normalization needs no new analysis.

**Alternatives.** Writing normalized audio into a new asset at split time was rejected: it multiplies media, breaks heal-splits and makes undo heavier. Storing normalization in the item gain was rejected because the user's own item gain would be overwritten and the mixer range (+12 dB) is too small for quiet sources.

**Consequences.** Split, copy, paste, duplicate and glue carry the take gain. Heal Splits only joins pieces with the same take gain. Playback and glue multiply item gain and take gain.
