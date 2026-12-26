# ADR-098 | An instrument from an audio item

Status: proposed, implemented for #223. Builds on [ADR-036](0036-provider-semantic-operations.md) and [ADR-062](0062-sample-analysis.md).

**Context.** To play part of a recording from keys, a musician exported it or set the Sampler's start and end by hand. An agent added a track, assigned the Sampler, bound the asset, converted frames to percentages and guessed the root.

**Decision.**

- **The provider says how it plays an item.** `InstrumentProvider::from_audio` receives the recording, the frames, and the item's pitch, gain, stretch, direction and fades. It returns its own state, the key that sounds as the item, and what it left out with a reason. Shared code names no instrument.
- **One operation, one undo step.** `tracks.add-from-item region type [offset frames] [slices]` adds a track after the item's track, with that state bound to the same recording. Nothing is copied or rendered, so the instrument plays exactly the selected frames. Without a range it takes the whole item.
- **The plan is a read.** `instrument_from_item` (`devices.from-item`) returns the changed parameters, `root` and `leftOut` before anything changes. Discovery marks the device types that offer this with `fromAudioItem`.
- **The root is measured.** The Sampler uses its pitch detection. Without a stable pitch the root stays at its default, and `leftOut` says so.
- **`slices` maps detected hits to consecutive keys.** An instrument that cannot do it declares so, and the operation refuses.

**Alternatives.** Composing existing operations in the desktop would leave the calculation out of reach of agents. Rendering the item first would keep its stretch, but would add a file and lose the rest of the recording.

**Consequences.** The Sampler does not stretch, so a stretched item plays at its original length and `leftOut` names it.

**Evidence.** `tests/unit/item_placement.cpp` compares the note with the frames of the recording. `tests/mcp/assets_workflow.py` and the production desktop workflow make a track.
