# What is ready to build on?

- ID: evidence
- Category: review
- Scope: Evidence selection and unresolved gates
- Reviewed: e76c0cc38ed033eb5be71890da3372f1bc02939f
- Implementation: partial
- Evidence: [Interactive gate](../verification/windows-vst3-instruments.md) identifies clean e811f2a binaries and test scope. [Routing checks](../verification/windows-routing.md) cover the serial subset.
- Sources: [Test tiers](../agents/testing.md), [compatibility](../agents/compatibility-acceptance.md), [current state](../agents/current-state.md)
- Related: [Playback](playback.md) · [Direction](direction.md)
- Limits: No owner acceptance inferred from technical results.
- Open: What device matrix and sustained workload will establish confidence beyond the current endpoint?
- Currency: current

## Explanation

For a consequential claim start with the [requirement](../specifications/README.md), follow the decision and inspect the executing source. Match the precise record to revision, build flags, artifact digest, fixture and endpoint. A verification desktop can contain fixture providers absent from production. A later documentation commit cannot upgrade the tested source.

### Reading across dates

The original desktop foundation described mono export and no hosted processors. [Production export](../engineering/production-export.md) and [interactive admission](instruments.md) supersede that description for current Windows production. Reference mono still exists. Do not globally replace the term or rewrite old results.

[Routing verification](../verification/windows-routing.md) extends the tested subset with mixed native and retained summation, independent SDK feedback, route changes during playback and historical WAV parity. That run covered a stateless kernel. [Processor inserts](../decisions/0029-processor-effects.md) require separate evidence. Physical transition quality, endpoint endurance and owner approval remain open.

[Workspace evidence](../verification/windows-workspace.md) separates matched JUCE images, native 96 DPI messages and device playback from pending owner review.

Windows component tests exercise WAV drops. An Explorer gesture and owner listening remain open. See [track lanes](../decisions/0025-track-lanes.md) and [Windows checks](../verification/windows-workspace.md).

A three-minute stereo waveform and five shorter inputs exercised import, undo, redo and reopen. See [Windows checks](../verification/windows-workspace.md#inline-bpm-and-full-song-import) for the separate streamed render and MP3 delay observation.
