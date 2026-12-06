# ADR-015 Native track processing

Status: accepted for the initial serial instrument and mixer increment.

Each MIDI track owns one instrument slot, addressed by the stable track ID. Instrument type and parameter IDs are explicit integers. Replacing the type resets the slot to the new type's defaults. Re-selecting the same type preserves its state. A placement resolves its existing source during preparation. Each placed note becomes a separate occurrence, even when the source ID, note ID or pitch is shared.

Format 4 adds the instrument choice and parameters. Readers map formats 1–3 to the fixed Reference Sine. Migration writes a separate file. Legacy reference WAV keeps its original mono synthesis and 0.18 velocity scale. Legacy live playback keeps its 0.13 velocity scale. The production renderer and Poly Synth use a common sample kernel.

Poly Synth uses a phase-reset oscillator and an analytic linear ADSR envelope. Sine, triangle, saw and square use bounded work per sample. Saw and square use polynomial step correction. Triangle uses polynomial slope correction. Frequencies at or above Nyquist are omitted. Milliseconds are floored to whole sample frames. Release starts from the held amplitude at note-off. Zero release ends at note-off. A seek or excerpt evaluates phase and envelope directly at the absolute occurrence offset. Stop, replacement and device restart discard the active preview. Arrangement synthesis has no mutable oscillator state to preserve.

Bounds are 262,144 expanded notes, 8,192 sounding occurrences, and 64 active occurrences including release tails. Preparation rejects excess polyphony rather than stealing voices. The immutable plan uses a balanced interval tree to prune expired occurrences during processing. Preparation and retirement stay on control or a worker. The existing callback publication generation protects seek and output state.

The initial topology is serial. Track gains and pan feed a stereo master with float headroom and output protection. The track ID remains the routing address for this slice. General graph nodes, effect slots and external plugin state will need separate preparation and lifecycle contracts.
