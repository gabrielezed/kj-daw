# Audio analysis

**Proposed contract for REQ-09.** Analysis jobs read a revision-scoped render or selected asset with explicit channel mapping, sample rate, range and windowing. Each result includes source/revision, frame start and length, units, algorithm and version. Begin with peak and RMS in linear amplitude and dBFS plus bounded waveform min/max bins; define numerical silence and empty-window behavior. Add true peak, loudness, dynamics, transients, phase, stereo correlation, FFT/STFT and masking observations with documented tolerances and window/hop options.

Return aggregate summaries or bounded pages instead of implicitly sending full audio. Respect audio export and external sharing permissions. Keep native processing and job scheduling outside the real-time thread. Accept known-value impulses, calibrated tones, silence, stereo polarity and alignment across requested excerpts. Define normative loudness references before advertising compliance.

**Implemented reference time-domain slice.** [API-004](../engineering/render-analysis.md) defines signed PCM16 normalization, sampled peak and RMS, silence, rail counts, half-open frame intervals and bounded min/max bins with revision provenance. Analysis runs in the offline job domain.

Production stereo analysis uses aligned half-open frame intervals and independent left and right measurements and waveform bins. The retained PCM is interleaved left/right. Pre-clamp counts describe floating-point samples over full scale, and post-clamp saturation counts describe PCM rails. [Stereo job schema](../engineering/render-analysis.md#production-stereo)

## Musical analysis of recorded audio

Requested by the owner for #154, extended on December 23, 2026. [ADR-062](../decisions/0062-sample-analysis.md) records the design and [the reference](../engineering/sample-analysis.md) the fields.

- Estimate the key from how the material unfolds: note lengths, phrase endings and successive stretches, not only which pitches occur.
- Report stretches in different keys separately when the material is long enough to tell.
- Keep the uncertainty visible. A fragment of a few notes returns several candidates and `ambiguous`, never one silent guess.
- Offer the same engine for a Sampler's sample and for an audio item, such as an a cappella vocal track, without requiring an instrument.
- Publish measured accuracy on material with known keys, for whole songs and for fragments, failures included.

Extended by the owner on December 23, 2026 ([ADR-063](../decisions/0063-confirmed-tempo-and-fit-advice.md)). An unaccompanied vocal must be enough for an agent to build a beat, remix or new instrumental around it at another tempo.

- Classical algorithms only, tempo included. Do not ask for the original song.
- Propose tempos, let a person confirm one by ear, and keep it with the recording. Then place phrases in bars and beats.
- List every scale that holds the notes, not only the likeliest key.
- Say how well an item sits over its base as advice: never blocking, never applied by itself, always with its reasons. A musician's choice is not questioned again.
- Drums and noise are not assessable. An item that already fits gets no proposals.
