# Project timing maps

Projects own separate stepped tempo and meter maps. Every source note retains its source-relative tick and every placement retains its project-relative start. A tempo edit changes elapsed and sample time. A meter edit changes bar, beat and snap context. Neither operation rewrites MIDI timing or links. The [arrangement extent](../../modules/audio/playback.cpp) includes clip and whole-pattern placement ends. Full [production output](production-export.md) can extend beyond that musical endpoint for prepared tails.

## Editing and identities

Each map has a required point at tick zero. Each point has a positive typed ID in the project timing namespace. The two maps share a monotonic allocator, independent of source IDs and track, clip and note IDs. Point order is ascending absolute tick. A map holds up to 4,096 points including its initial point. Two points in the same map cannot occupy one tick. A tempo and a meter point may share a tick. The point at a boundary takes effect at that boundary, including at the maximum project tick.

Tempo is 10,000–999,000 milli-BPM. Meter numerator is 1–32 and denominator is one of 1, 2, 4, 8, 16, 32. Each notated denominator unit counts as one beat. A 6/8 bar therefore has six 480-tick beats. A 3/4 bar has three 960-tick beats. Both span 2,880 ticks. Accent grouping, swing, pickup bars and tempo ramps are future capabilities.

Meter points start on whole bar boundaries as measured under the preceding meter segment. A batch whose resulting map would leave a meter point off its boundary fails with the point's tick. Edit or move the affected points in one batch when needed. Neither later points nor musical material move automatically.

| Action | Registry fields in order |
| --- | --- |
| `tempo.add-point` | `start` project tick, `milliBpm` |
| `tempo.edit-point` | `point` tempo ID, `milliBpm` |
| `tempo.move-point` | `point` tempo ID, `start` project tick |
| `tempo.remove-point` | `point` tempo ID |
| `tempo.set-ramp` | `point` tempo ID, `ramp` (0 or 1; linear ramp to the next tempo point, [ADR-043](../decisions/0043-continuous-tempo-ramps.md)) |
| `meter.add-point` | `start` project tick, `numerator`, `denominator` |
| `meter.edit-point` | `point` meter ID, `numerator`, `denominator` |
| `meter.move-point` | `point` meter ID, `start` project tick |
| `meter.remove-point` | `point` meter ID |

Additions require a positive tick. Initial points can be edited. A move of the initial point to tick zero is a no-op. Any actual move or removal of it is invalid. IDs are decimal strings in IPC and MCP. Operations use `project.write`, with revision-bound preview, atomic commit and shared undo/redo. Receipts return `createdTiming` in allocation order. Preview and failure consume no IDs. Undo retains the allocator watermark. Unknown IDs return `missing`, malformed input returns `format`, invalid map relationships return `invalid`, exhausted capacity returns `limit` and stale writes return `conflict`. A batch that leaves points off a bar line fails with the command that did it and lists each point with the bar lines around it. Moving or removing them in the same batch makes the change valid.

`project.set-tempo` retains its existing behavior when the map has one point. With more than one explicit point it returns `invalid` and directs callers to `tempo.edit-point`. The project inspector edits the point at zero. Double-click the transport BPM to edit the point active when the editor opens. The editor retains its ID and base revision during playback. Enter or focus loss commits. Escape cancels.

## Numerical contract

For rate R and a tempo B in milli-BPM, a tick lasts 125R/(2B) units. At a requested tick, sum the rational duration of every elapsed segment and the requested portion of the active segment. Floor the cumulative endpoint once. At R = 1,000 this gives elapsed milliseconds. At the supported sample rate it gives the absolute sample frame. The quantization error is in `[0, 1)` output units and the arithmetic error before endpoint quantization is zero. This preserves the constant-tempo floor rule at 8,000–192,000 Hz, including fractional BPM values.

Preparation constructs the least common multiple of the segment denominators using unsigned 32-bit limbs. The denominator needs at most 4,096 × 21 bits. Whole units and the exact fractional remainder are accumulated separately. For a lookup segment with denominator d and start time w + r, store w and floor(r × d). For an integer d-scaled local endpoint k, floor(w + r + k/d) equals w + floor((floor(r × d) + k)/d). A leading-limb floating estimate speeds preparation of floor(r × d). Exact integer comparisons determine the quotient and bound the fallback.

An immutable segment index uses binary search by tick or by floored segment-start frame. A forward lookup does one integer multiply and division after the search. The inverse chooses the greatest in-range tick whose floored frame is at most the requested frame. When several ticks share a frame, including across tempo changes, it chooses the last one. At and beyond project end playback returns the exact clip extent. The general index clamps to tick 0…1,000,000,000 and returns the maximum supported tick for larger frames. Public query and render inputs reject out-of-range ticks or rates. At the supported limits the largest local duration product is 2.4 × 10^16; the largest absolute frame is 1.2 × 10^12. Local inverse products are bounded by one segment's duration product plus at most two denominators. These fit unsigned 64-bit arithmetic.

The meter index stores starting bar numbers alongside the points. Bars and beats are one-based. Tick within beat is zero-based. The current bar is half-open. Conversion supports position to and from bar/beat/tick, previous and next bar, and nearest bar snapping with ties upward. The last bar may extend beyond the legal tick range, with seek targets clamped to it. Quarter-note subdivisions use a fixed tick origin, independent of the meter beat lines. Binary snap includes 240, 480 and 960 ticks, and triplets include 160 and 320. Snap Off preserves the unsnapped tick.

The transport's third musical position field shows which quarter of the meter-defined beat contains the playhead. Exact point editing and position queries expose project ticks.

## Desktop walkthrough

1. Open a copy of `tests/fixtures/lantern-crossing.kj`, or start a blank project and create a MIDI track and pattern. Use **Duplicate Linked** for repetitions.
2. At tick zero, double-click the transport BPM to set the initial tempo. Open **Conductor** above the arrangement. Double-click a tempo lane position to add a point. Use the BPM and Project tick fields to set exact values. Right-click a marker to edit, move or remove it.
3. Double-click the Meter lane near a bar start and choose 3/4 or 6/8. The editor proposes the nearest bar boundary. If the proposed edit would leave a later point off a bar boundary, the edit is rejected.
4. Click the ruler to seek. With the conductor visible and the arrangement focused, use Alt+Left/Right to step through bar boundaries. Alt+T and Alt+M open the tempo and meter actions at the playhead. Read the effective BPM, time signature, bar position and elapsed time in the transport.
5. Play across the changes. In Lantern Crossing the first acceleration is at bar 3 and the 6/8 bridge starts at bar 5. The introduction reprises in 4/4 at bar 9 with an independent variation. Sustained crossing tones in the third track span tempo boundaries.
6. Undo and redo, save under a new name, reopen and inspect the timing points and links. Export a WAV. The full Lantern Crossing fixture ends at tick 34,560. At 48 kHz it renders 899,143 mono PCM16 frames, approximately 18.732 seconds.

The piano roll uses a local 4/4 grid for every source, including a placed or linked source. Its ruler and note quantization use source ticks. The playhead in a placed source subtracts that placement's absolute start and is visible only in its range. Unplaced sources have no arrangement playhead. This keeps editing predictable when the same pattern appears in several meter regions.

## Runtime and external access

Playback maps each note's absolute start and end separately, including notes that cross a step and linked occurrences in different regions. Offline full, excerpt, and candidate renders use the same endpoint rule and keep the original voice phase and envelope at the excerpt start. Mixer gain and output paths retain their existing renderer-specific behavior.

During an active edit, plan preparation runs on control. The outgoing plan can keep playing while preparation runs. Publication keeps the latest accepted musical tick and invalidates the processed position flag and old callback generation. On the first block of the new plan, the device-to-project offset is reconstructed from that tick. Concurrent seek is ordered on control and supersedes a stale callback result. Undo and redo use the same policy. Meter-only edits preserve the mapping. Device restart stays paused and project replacement stops at tick zero. A rejected or superseded block may be silent during plan handoff. Long-session reliability and transition artifacts still require device verification.

Live protocol 1 keeps the legacy 29-operation `api.discover` response and advertises `live.timingVersion: 1`. `api.discover-timing` and current headless discovery return all 37 operations. Revision-bound `tempo.list` and `meter.list` pages include `id` and `start` plus the applicable tempo or signature. `timing.position` returns the result for a project tick and sample rate. MCP uses `kj_query` kinds `tempos`, `meters` and `timing`. The MCP worker forwards the timing calculation. See the [live protocol](live-protocol.md#queries-and-transactions), [transport](live-transport.md) and [verification record](../verification/windows-musical-timeline.md).
