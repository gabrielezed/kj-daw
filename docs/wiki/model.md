# Which edit affects every repetition?

- ID: model
- Category: system
- Scope: Time, ownership and transaction boundaries
- Reviewed: ed4982cfcb62d05188581135c9f8542686c5e61c
- Implementation: implemented
- Evidence: [Channel Rack checks](../verification/windows-channel-rack.md) cover shared notes and placement workflows. [Routing checks](../verification/windows-routing.md) cover the serial subset.
- Sources: [Project](../../modules/project/project.cpp), [Session](../../modules/commands/session.cpp), [ADR-019](../decisions/0019-multi-instrument-patterns.md)
- Related: [Storage](storage.md) · [Clients](clients.md)
- Limits: Undo is session-local. Persistent variants remain specified.
- Open: How will [persistent comparisons](../specifications/08-version-control.md) identify edits to shared material across branches?
- Currency: current

## Explanation

A track supplies the instrument. A MIDI source owns notes. A clip locates a source in arrangement time. A whole-pattern placement locates an ordered set of equal-length lanes, each binding a source to a track. The same destination can receive several lanes. Row order is presentation or musical order, never identity.

Follow a note back through its lane before editing. A source change reaches linked uses. Moving a placement changes its start. For one fill use Make Unique, cloning distinct sources once to retain internal aliases while sharing instrument settings. Lane removal leaves the source. Rebind references in the same transaction before deleting a destination. See [rack rules](../engineering/channel-rack.md).

At 960 ticks per quarter a local offset of 480 at arrangement tick 3840 sounds at tick 4320 for a simple untrimmed placement. Convert through the [stepped tempo map](../engineering/timing-maps.md) across the interval. The local 4/4 grid cannot determine the project bar after a meter change.

### Publication

Read a snapshot, prepare typed commands against its revision, preview without publishing, then commit against the checked base. An invalid last command must leave the entire batch unpublished. Undo and redo restore content under a new revision. A stale writer must reread even when the notes look identical. Preserve the allocator watermark so an old selection cannot acquire a new meaning.

The [project](../../modules/project/include/kj/project.hpp) owns group IDs, track destinations and ordered slots independently of pattern and clip links. Editing the track path reaches every use of its instrument. Delete a referenced group only with an atomic reroute.

Parent IDs organize tracks independently of explicit routing. Each track can combine instrument events and one whole WAV. See [track lanes](../decisions/0025-track-lanes.md) and [Windows checks](../verification/windows-workspace.md).
