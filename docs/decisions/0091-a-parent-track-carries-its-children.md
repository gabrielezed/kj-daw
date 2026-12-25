# ADR-091 | A parent track carries its children

Status: accepted by the owner on December 25, 2026, implemented for ROUTE-004 (#232). It replaces "nesting has no implicit signal path" in [ADR-025](0025-track-lanes.md) and "folder membership has no signal meaning" in [ADR-024](0024-serial-routing.md).

**Context.** `Guitar` holds `Take A` and `Take B`, and each take holds its microphones. Muting `Take A` or lowering `Guitar` changed nothing below them. Groups could do it, but there are at most 16 and they do not nest. The owner expects what every DAW does.

**Decision.**

- **The output says it.** The output of a track is a group, the master (0) or its own parent. No other track is allowed, so the hierarchy keeps the graph free of cycles. A track plays into its parent when both IDs match, and the model needs no new field.
- **The parent processes the sum.** Its own material and its children pass through its inserts, fader, pan, mute, sends and output. A mono parent keeps the level of its own material at the centre, and its pan becomes the balance of the sum.
- **Mute and Solo act on the branch.** Muting a parent also silences the sends of its children. Soloing a parent lets its children be heard. Soloing a child keeps its parents open without their own material. The fader of a parent does not change the sends of its children, which leave before it.
- **New children go to their parent.** `tracks.add-child` sets the output. `tracks.set-parent` and a move follow the new parent when the track played through the old one, or when a root track that played to the master moves in. A track sent elsewhere keeps its output, and `routing.output` sets any of the three.
- **Compensation at each level.** A parent aligns its children and its own material before its inserts.
- **Separate files.** An export of a parent holds its children. By default the set names the tracks with material, without repeating a parent that has none of its own, and the report says whether the files add up to the mix.
- **Format 26** has the records of format 25 and accepts the parent in `route`. Files of earlier formats keep their outputs, so nested tracks go on playing beside their parent until someone changes them.

**Alternatives.** A switch on the parent, or a separate folder track, would add a second way to say where a track plays. Changing older projects on opening would change how they sound.

**Consequences.** An earlier KJ refuses format 26. A track with children uses a mixer channel even without material. The mix order follows the hierarchy, children first.

**Evidence.** `tests/unit/parent_tracks.cpp` checks sums, mute, solo, sends, eight levels with latency at each, exports, saving, descriptions and combination. `tests/integration/headless.cmake` renders `lantern-crossing-v25.kj` before and after migration and compares both with the audio of the build before this change. Desktop checks run on Windows.
