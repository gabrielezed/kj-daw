# ADR-097 | A snap point for audio items, and edits that carry a whole item

Status: proposed, implemented for #222. Extends [ADR-057](0057-region-pitch-and-stretch.md).

**Context.** The accent of a vocal chop or a cymbal swell comes after its start. To put it on a beat, an agent computed the start in frames and repeated the calculation after every move or stretch. One chop also took four operations: add, properties, pitch and fades. Eight rising repeats took more than thirty.

**Decision.**

- **The snap point belongs to the item.** `AudioRegion::snap` counts the source frames that play before the accent. 0 means none, and the start is what lands on the grid. It is kept in source frames, in playing order, so it stays on the same sound when the item is stretched, trimmed, split or reversed. A cut that removes the accent clears it.
- **Operations that place an item take the accent's tick.** `audio-regions.place`, `.align`, `.duplicate` and `.add-repeats` compute the start from the tempo map. They refuse a place where the item would begin before the project. `audio-regions.move`, `.add` and `.trim` keep taking the start, so existing clients see no difference. `set-time-pitch` on an item with a snap point keeps the accent in place and moves the start.
- **`audio-regions.place` carries everything about a new item**, and `.duplicate` copies everything except the group. `.add-repeats` adds copies at a fixed step. Each may add cents and centi-dB to the one before it. A copy past the limits refuses the whole operation.
- **Optional fields.** A field that ends in `?` in the registry comes last and has a default. Discovery publishes `required: false` and `default`. In a text record the trailing ones are left out. In JSON and Lua any of them can be missing.
- **The name is `add-repeats`** because `repeat` is a keyword in Lua, where every operation is also a function.
- **Format 30** writes the snap point after stretch and pitch, only when there is one.
- **The desktop uses the same operations.** Dragging puts the accent on the grid, F2 shows and edits the point, and the item menu has Snap Point and Repeat.

**Alternatives.** A snap point on the recording would be shared by all chops of one file. A snap point in ticks would move off the sound with every tempo change. A general `audio-regions.set` with any subset of fields would need a second way to declare fields, while optional last fields serve every operation.

**Consequences.** Ticks are coarser than frames, so an accent can sit up to half a tick from its beat. An earlier KJ refuses format 30.

**Evidence.** `tests/unit/item_placement.cpp`, `tests/integration/headless.cmake` with `lantern-crossing-v29.kj`, `tests/mcp/assets_workflow.py` and the production desktop workflow.
