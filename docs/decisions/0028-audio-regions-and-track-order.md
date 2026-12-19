# ADR-028 | Audio regions, clip splitting and track ordering

The owner needs to cut tails, split clips with S, rearrange audio and reorder tracks by dragging. Format 9 stored one whole-file audio placement per track (`lane PARENT ASSET START`), which cannot represent a cut, a trimmed head or two pieces of the same file.

Format 10 replaces that placement with ordered audio regions. A region has a typed `AudioRegionId` from the shared project watermark, an immutable asset reference, a project start tick, a source frame offset and a frame count. Regions on a track never overlap, are sorted by start and stay within their asset. A project holds at most 4,096 regions. Format 9 migration turns a non-zero placement into one whole-file region with a fresh ID. `tracks.set-audio` stays readable for older clients and now replaces all regions of the track with one whole-file region.

API 1 adds `audio-regions.add`, `audio-regions.move` (also to another track), `audio-regions.trim`, `audio-regions.split`, `audio-regions.remove`, `clips.split` and `tracks.move track parent position`. Splitting keeps the left identity and allocates the right one. A clip split re-bases the right half's notes into a new independent source so both halves stay editable. `tracks.move` places a track with its whole subtree at a zero-based position among the children of a parent, or among the roots when the parent is zero, and rejects cycles and hierarchies deeper than eight levels. All operations use the checked base revision, failure-atomic Session transition and shared undo.

Playback converts region boundaries through the tempo map, so region ends follow tempo changes in ticks while sample content stays fixed. The desktop draws regions from a per-asset peak pyramid (minimum, maximum and RMS per bucket) built at admission and reads samples directly when one bucket is narrower than a pixel.

Alternatives considered were source-level non-destructive edit lists inside the asset and clip-like audio sources shared between tracks. Both add a second identity namespace without serving the current editing need. Reconsider when fades, crossfades, time-stretching or comping are specified (AUDIO-002).
