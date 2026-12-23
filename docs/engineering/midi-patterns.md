# Reusable MIDI patterns

The project library owns each MIDI source once. The arrangement owns named placements under tracks, each with a project start and one source reference. Initial placements cover the full source from offset zero. A source may be unplaced. Its editor uses source-relative time. On a placement, the piano roll maps the project playhead through the placement's start. In the library editor keyboard audition remains available and there is no arrangement playhead.

Every source uses the same local 4/4 note editor in the library and on an arrangement placement. Changes in project tempo and meter change playback timing and arrangement bar context while retaining the source's note positions and quantization grid. [Timing maps](timing-maps.md)

| Action | Command and effect |
| --- | --- |
| Create a clip | `clips.add` creates an independent source with the clip's initial name and length and places it on the track. Later source and clip names can differ. |
| Create or copy a library source | `sources.add` creates an empty source. `sources.duplicate` copies notes with fresh note IDs and returns a fresh source ID. |
| Place or rebind | `clips.place-source` places the complete source. `clips.rebind-source` preserves clip ID, name, position and track, adopting the new source length. |
| Duplicate linked | `clips.duplicate-linked` creates a placement with the same source ID and a new placement ID. Its start and track are independent. |
| Duplicate independently | `clips.duplicate` preserves its independent copy meaning. It creates a new placement, source and note identities. |
| Make Unique | `clips.make-unique` copies the source and notes and switches the selected placement while preserving its ID, name, position and track. |
| Rename or resize | `sources.rename` and `clips.rename` affect separate names. `sources.resize` updates all references and validates note ranges and the project range of every placement. `clips.resize` allows resize of an unshared source and rejects a shared resize. |
| Remove | `clips.remove` removes the placement. `tracks.remove` removes its placements. Sources survive either action, because a source is a project-level entity that may legitimately have no placements. `sources.remove` requires zero references and reports referencing clip IDs when rejected. `sources.remove-unused` (routing profile, no fields) removes every source that no clip or pattern lane references; put it in the same batch as `tracks.remove` or `clips.remove` to clean up in one undo step. Undo and redo restore the graph with allocator watermarks retained. |

`midi.add-note` and clip-scoped group edits resolve the source through the clip. Place-independent equivalents are `sources.add-note`, `sources.move-notes`, `sources.quantize-notes` and `sources.duplicate-notes`. Direct `midi.edit-note` and `midi.remove-note` address the canonical note ID. Every linked view exposes those same note IDs. Playback and rendering resolve each occurrence from placement position and source notes on the immutable snapshot.

The live list methods are `sources.list`, `sources.notes.list`, `clips.list` and `midi.notes.list`. Source metadata includes name, length, note count and placement count. Each page requires the current revision. Clips expose `sourceId`. Transaction receipts return `created` for track, clip and note IDs and `createdSources` for the separate source namespace. Preview returns provisional IDs in the same form as commit. These additions preserve API and live protocol version 1. See the [live protocol](live-protocol.md).

## Desktop walkthrough

1. Start a blank project and add a MIDI track. Open **Patterns** beside the arrangement tools, or press Ctrl+B.
2. Select **New**. The piano roll opens an unplaced four-bar pattern. Enter notes and use **Properties** in the library to name the pattern.
3. Select a destination track and click **Place at Playhead**. In the arrangement, right-click the clip and select **Duplicate Linked** twice, using the new placement each time. Drag a repetition to reposition it. A link mark identifies linked clips.
4. Open any repetition in the piano roll, check the shared placement count, and edit a note. Open a second repetition to see the same edit.
5. Right-click the final repetition and choose **Make Unique**. Edit its notes, then use undo and redo to compare. Play the arrangement, save to a new file, close it and reopen it.

The test fixture `tests/fixtures/harbor-signals.kj` is a 16-bar reference arrangement. Open a copy to edit it. Bass and harmony repeat linked sources. The final melodic placement uses its own source. KJ plays the arrangement with the built-in reference sine instrument.
