# Musical time and events

**Contract for REQ-02.** A `Tick` is a signed 64-bit position at 960 ticks per quarter note. Project positions and exclusive range ends are within 0–1,000,000,000. Positive note durations and half-open source and placement ranges retain musical positions independent of editor snap. Each MIDI note uses source-relative ticks and each placement uses project-relative ticks. Elapsed time and unsigned sample frames have separate units. Future sample-origin recordings need explicit anchoring semantics.

The project owns independent tempo and meter maps, both in effect from tick zero. Stepped tempo uses integer milli-BPM (10,000–999,000). Integrate elapsed time across segments and floor only the cumulative endpoint. Live preparation and offline rendering use the same conversion at a given rate from 8 to 192 kHz. Inverse lookup chooses the last tick whose quantized frame has arrived, while playback ends on the exact arrangement extent. Empty quantized ranges produce no samples.

Meter changes occur at whole bar boundaries and affect only musical labeling and snap. A change that invalidates a later meter point requires a coordinated edit in the same transaction. Bars and beats are one-based, with six eighth-note beats in 6/8. Quarter-based binary and triplet subdivisions remain independent of meter-defined beat length. See the [timing contract](../engineering/timing-maps.md) for precise grid, boundary, rounding, overflow and preparation semantics.

An instrument's release is measured from the exact note-off frame. The production plan and unbounded-by-range project render include an admitted release past the last arrangement tick, subject to the playback and render bounds. Explicit render ranges still use half-open tick endpoints.

Ramp integration, accent grouping, pickup bars, event ordering for CC/MPE and automation, microtonality and higher-resolution encodings remain open. Verify format migration, rational conversion, tied boundaries, triplets, long-form drift and cross-block behavior with independent numerical references.
