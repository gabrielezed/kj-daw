# Audio analysis

**Proposed contract for REQ-09.** Analysis jobs read a revision-scoped render or selected asset with explicit channel mapping, sample rate, range and windowing. Each result includes source/revision, frame start and length, units, algorithm and version. Begin with peak and RMS in linear amplitude and dBFS plus bounded waveform min/max bins; define numerical silence and empty-window behavior. Add true peak, loudness, dynamics, transients, phase, stereo correlation, FFT/STFT and masking observations with documented tolerances and window/hop options.

Return aggregate summaries or bounded pages instead of implicitly sending full audio. Respect audio export and external sharing permissions. Keep native processing and job scheduling outside the real-time thread. Accept known-value impulses, calibrated tones, silence, stereo polarity and alignment across requested excerpts. Define normative loudness references before advertising compliance.

**Implemented reference time-domain slice.** [API-004](../engineering/render-analysis.md) defines signed PCM16 normalization, sampled peak and RMS, silence, rail counts, half-open frame intervals and bounded min/max bins with revision provenance. Analysis runs in the offline job domain.

Production stereo analysis uses aligned half-open frame intervals and independent left and right measurements and waveform bins. The retained PCM is interleaved left/right. Pre-clamp counts describe floating-point samples over full scale, and post-clamp saturation counts describe PCM rails. [Stereo job schema](../engineering/render-analysis.md#production-stereo)
