# ADR-019 Multi-instrument patterns

PATTERN-002 adds project-owned patterns and arrangement placements to the format 6 model. A pattern owns its ordered lane bindings and positive tick length. Every lane references a project MIDI source of that length and an existing destination track. Multiple lanes may target one track. Shared sources may appear within a pattern, in other patterns, or in ordinary clips. Notes remain owned by their source. Tracks retain their instrument, resource bindings and mixer.

Pattern, lane and pattern placement IDs use the existing document entity allocator. A pattern placement references the whole pattern at a project tick. A dedicated arrangement lane can select and move these occurrences as units. Ordinary clips retain their semantics. Grouping materialized track clips would require synchronizing their movement, length, duplication and persistence. Storing notes directly in pattern lanes would introduce another editing and playback representation.

Removing a lane or an unused pattern leaves its sources available. Track deletion requires removing or rebinding referring lanes in the transaction. Source deletion requires removing all ordinary clip and lane references. Pattern resize updates each of its distinct lane sources and rejects a resize when a source is shared outside that pattern or a note would no longer fit. Independent duplication clones each distinct source once, allocates new note and lane IDs, and retains track IDs. Linked duplication shares the pattern. Make Unique retains the placement ID and start and switches its pattern reference to an independent copy.

Format 7 stores pattern, lane and placement records. Formats 1–6 decode as projects with an empty pattern collection. Arrangement playback and rendering resolve source occurrences through shared traversal. Preview uses the same destination routing and source timing at project tick zero. The initial meter provides the local bar reference.

Equal source lengths simplify full-pattern placement and safe resize. Independent lane lengths and offset or partial pattern placement require separate semantics.
