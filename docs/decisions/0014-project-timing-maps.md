# ADR-014 Project timing maps and exact endpoints

**Status.** Implemented for the stepped MIDI timeline. See the [timing contract](../engineering/timing-maps.md).

Tempo and meter live in canonical project state, with their own stable identity namespace and format 3 records. Older formats reconstruct the initial tempo and 4/4 meter without changing their entity watermarks. Edit commands validate the entire resulting map at the transaction boundary. An incompatible later meter point causes rejection. Atomic batches support coordinated edits to several points.

The project target prepares an exact rational prefix at a requested output rate. An immutable segment index stores precisely the integers required to floor endpoints and invert the frame mapping. Constant tempo continues to floor absolute endpoints. Independent elapsed-time and sample-rate indexes use the same calculation. A mutable accumulator in the callback would lose random access and make handoff stateful. Accumulating individually rounded segment frames would introduce drift.

Playback publishes the new plan at the accepted musical cursor and invalidates prior callback generations. Rendering consumes its admitted snapshot or preview candidate. Meter indexes are independent of sample time. The piano roll keeps its source-relative grid and derives its placed playhead from the arrangement cursor.

The existing protocol and batch versions carry the eight new commands. Separate timing discovery preserves strict legacy discovery clients. The ambiguous legacy tempo mutation fails when the map has several points. The existing project edit and runtime/audio scopes remain independently authorized.

Reconsider preparation and reclamation costs with long, dense sessions. Ramps would require a separately specified numerical and editing contract. Alignment for sample-anchored material, swing, production grouping and measured handoff continuity remain future work.
