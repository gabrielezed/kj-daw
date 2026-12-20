# ADR-035 | Sampler editing and audio position hints

Status: implemented on `claude/project-thread-aatrhr` for INST-002, at the owner's request of December 20, 2026 to work on sample cutting, pitch, root note and the rest of the sampler.

**Context.** Sampler schema 1 stored start and end in whole permille of the source, which is too coarse to cut a sample (1 permille of a 10-second sample is 10 ms). It had no transposition, loop, reverse, amplitude envelope beyond a linear release, or slicing, and the generic instrument editor showed only sliders, so cutting meant guessing percentages.

**Decision.**

- Sampler schema 2. Start, end, loop start and loop end are continuous percentages of the source frames. Values within a millionth of a frame of a whole frame snap to it, so any frame is reachable for any length and migrated bounds select the same frames. New parameters: fade in and out at the cut points, reverse, transpose (±48 semitones), fine tune (±100 cents), follow keyboard, a Sustain loop playback mode with loop crossfade, attack, decay and sustain (release keeps its id and now reaches 10 s), velocity sensitivity, equal slices mapped to consecutive keys from the root, and linear or cubic (Catmull-Rom) interpolation.
- The provider migrates schema 1 by dividing start and end by ten and choosing linear interpolation. Every other new parameter defaults to schema 1 behaviour, so old projects render identically. Edits store schema 2.
- Contract evolution: `ParameterDescriptor::binding`, an optional presentation hint. A numeric parameter that names one of the provider's audio bindings is a position within that source, with minimum at the first frame and maximum at the end. Catalog validation rejects hints on boolean or choice parameters, on empty ranges and on unknown bindings. Discovery publishes it as `"binding"` in each parameter row, so agents can tell positions from other values.
- The generic instrument editor draws the bound asset's waveform from the exact peak cache, with a draggable marker for each hinted parameter, wheel zoom around the pointer, Shift+wheel to scroll and double-click to show the whole source. A drag commits one `SetDeviceParameter` at the drag-start revision. The editor knows no provider identities or parameter names.

**Constraints kept.** Notes stay reconstructible at any offset with bounded work and no history, inside the 64-byte prepared payload: the payload carries per-note values and pins a shared prepared configuration that owns the media handle. Loops, crossfades, envelopes and slices are computed analytically from the offset.

**Alternatives.** A dedicated sampler editor owned by the provider module was rejected for now: it would need a native editor contract for built-in instruments, while the hint serves any sample-based provider. Integer millionths were rejected because they are still coarser than a frame for long sources.

**Not included.** A filter, choke groups or a voice limit, stereo output and pitch bend need state across notes or blocks, which prepared notes do not have. They require a retained sampler processor with audio bindings (a further contract change). Transient-based slicing and root note detection need analysis extensions.

**Reconsider** when a retained processor can receive resolved audio assets, or when providers need richer editor hints than positions.
