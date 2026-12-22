# ADR-035 | Sampler editing and audio position hints

Status: implemented on `claude/project-thread-aatrhr` for INST-002, at the owner's request of December 20, 2026 to work on sample cutting, pitch, root note and the rest of the sampler.

**Context.** Sampler schema 1 stored start and end in whole permille of the source, which is too coarse to cut a sample (1 permille of a 10-second sample is 10 ms). It had no transposition, loop, reverse, amplitude envelope beyond a linear release, or slicing, and the generic instrument editor showed only sliders, so cutting meant guessing percentages.

**Decision.**

- Sampler schema 2. Start, end, loop start and loop end are continuous percentages of the source frames. Values within a millionth of a frame of a whole frame snap to it, so any frame is reachable for any length and migrated bounds select the same frames. New parameters: fade in and out at the cut points, reverse, transpose (±48 semitones), fine tune (±100 cents), follow keyboard, a Sustain loop playback mode with loop crossfade, attack, decay and sustain (release keeps its id and now reaches 10 s), velocity sensitivity, equal slices mapped to consecutive keys from the root, and linear or cubic (Catmull-Rom) interpolation.
- The provider migrates schema 1 by dividing start and end by ten and choosing linear interpolation. Every other new parameter defaults to schema 1 behaviour, so old projects render identically. Edits store schema 2.
- Contract evolution: `ParameterDescriptor::binding`, an optional presentation hint. A numeric parameter that names one of the provider's audio bindings is a position within that source, with minimum at the first frame and maximum at the end. Catalog validation rejects hints on boolean or choice parameters, on empty ranges and on unknown bindings. Discovery publishes it as `"binding"` in each parameter row, so agents can tell positions from other values.
- Contract evolution: `ParameterDescriptor::group`, a second optional presentation hint. Editors show parameters of one group together in descriptor order; two positions within one binding and group bound a region of the source. Discovery publishes it as `"group"`. A parameter with unit `note` is a MIDI note and editors may show its name (60 is C4).
- Owner direction of December 20, 2026: device editors use knobs, faders and LEDs in titled panels rather than rows of horizontal sliders, in the manner of FL Studio's Sampler and Edison. The generic editor now lays out one panel per group (ungrouped parameters share a panel named after the device) with rotary knobs for numbers, LED switches for booleans and menus for choices, at 780 px wide. The waveform sits on top: the first region (the played part) stays bright and the rest is dimmed, later regions such as the loop are tinted and named by their labels' shared first word, and a region covering the whole source is not drawn.
- The generic instrument editor draws the bound asset's waveform from the exact peak cache, with a draggable marker for each hinted parameter, wheel zoom around the pointer, Shift+wheel to scroll and double-click to show the whole source. A drag commits one `SetDeviceParameter` at the drag-start revision. The editor knows no provider identities or parameter names.

**Constraints kept.** Notes stay reconstructible at any offset with bounded work and no history, inside the 64-byte prepared payload: the payload carries per-note values and pins a shared prepared configuration that owns the media handle. Loops, crossfades, envelopes and slices are computed analytically from the offset.

**Alternatives.** A dedicated sampler editor owned by the provider module was rejected for now: it would need a native editor contract for built-in instruments, while the hint serves any sample-based provider. Integer millionths were rejected because they are still coarser than a frame for long sources.

**Not included.** A filter, choke groups or a voice limit, stereo output and pitch bend need state across notes or blocks, which prepared notes do not have. They require a retained sampler processor with audio bindings (a further contract change). Transient-based slicing and root note detection need analysis extensions.

**Reconsider** when a retained processor can receive resolved audio assets, or when providers need richer editor hints than positions.

## Schema 3 amendment for #40

Keep the project format unchanged. The provider owns a boolean velocity mapping and an optional ordered list of interior boundaries in its blob, four little-endian bytes per boundary in billionths of the selected range. Validate order, bounds and count. An empty list retains exact integer division for prior schemas. Relative positions survive trims and rebinding. Fixed frame markers would require a policy for invalid positions after either edit. The operations in [Native Sampler](../engineering/native-sampler.md) expose every boundary without requiring a client to inspect the blob. Revisit for independent time stretching.

## Schema 4 amendment for #76

Prepared notes may now play two channels: `PreparedNote::make_stereo` adds one signal to each side and still gives the mono sum to mono readers. Notes stay stateless and inside the 64-byte payload, so stereo does not need the retained sampler assumed above. The mixer treats a channel with stereo notes like audio items: unity gain at centre and balance panning. The new `stereo` parameter defaults to on. Schemas 1 to 3 migrate with it off, because their projects were mixed around the mono sum and its constant-power pan. Discovery reports `outputs` 2 for instruments that can play stereo.
