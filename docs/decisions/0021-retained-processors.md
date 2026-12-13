# ADR-021 Retained stereo instrument processing

**Status PARTIAL, RT-001.** A prepared note can reconstruct sound at an arbitrary offset. A retained track needs a unique sequence of calls for all its occurrences. The two paths share the stereo mixer. Keeping the note path preserves the historical and native contracts. A mutable processor per note would lose shared voice allocation, envelopes and modulation.

## Boundaries and changes

The [target graph](../agents/architecture.md) is unchanged. The production composition root registers static native descriptors. Only the test composition registers the stateful fixture.

- Device contracts depend on foundation. InstrumentProvider now selects exactly one of three factories. The retained factory consumes effective DeviceState and ProcessorSetup (sample rate, maximum block, stereo layout and offline flag). It constructs, restores and prepares or rejects the setup. RetainedProcessor defines activation, real-time reset/process, quiescent configuration capture, deactivation and RAII release. ProcessorTiming reports fixed latency and signed tail frames. ProcessorEvent carries MIDI data, paired occurrence token and sample offset. ProcessorContext supplies input frame, tick, stepped tempo, meter and pattern-loop flag. Processing implies playing.
- Audio depends on project, platform and Threads. PlaybackPlan owns each ProcessorTrack exclusively. Only one processing consumer may advance a schedule. Mixer-only republication shares the same schedule with that consumer. Offline and candidate rendering create fresh instances. MusicalBoundary splits blocks at conductor changes. MixScratch adds one right channel and a fixed event buffer. Preparation distinguishes live and offline use and accepts cancellation for pattern previews.
- Desktop depends on audio and JUCE at the edge. The message timer polls one worker for retained schedules. Source snapshot identity, pattern, device rate and cancellation on workspace replacement reject obsolete results. The old schedule can continue during a running edit. Publication uses the existing generation and hazard checks. A stale block is silenced. Mixer edits reuse DSP. A new play request during pending preparation can require retry.
- The verification provider depends on device contracts. No catalog, project format, operation, ABI, scanner, filesystem authority or MCP inventory was added. These contracts apply equally to a native stateful synthesizer.

## Signal and budgets

Use the existing placement expansion and exact frame conversion. A token pairs each expanded on/off independently of pitch, source note ID or provider voice allocation. Tokens are local to one schedule. Order by frame, offs before ons, then token. Omit zero-frame notes. Enforce existing occurrence budgets and 64 combined held notes and native tails, 16 retained lanes and 512 events per lane in any 256 frames. The provider owns its internal release polyphony. Muted lanes continue processing. Stereo balance attenuates only the opposite side linearly. Native mono pan is unchanged.

Prime and discard up to 256 frames on reset, then feed input ahead by that fixed latency. Reject larger delays and unknown or over-budget tails. Delay, layout or resource changes require replacement. Dynamic delay changes are unsupported. Full output extends to the last release. Stop silences output. Seek, restart, structural edits and loop wraps reset on next processing and drop earlier voices and tails. A processor must tolerate unmatched offs after reset. Pattern loops cut at the pattern end. Excerpts process from zero and discard the prefix, charging every retained lane through the end and intersecting native work from zero. Reject reconstruction beyond the existing job duration and work limits. Check cancellation between blocks.

## Admission boundary

Historical at the first checkpoint. [ADR-022](0022-processor-lifecycle.md) supersedes this section.

Supported providers must be trusted, bounded and thread-flexible. Live activation runs on a preparation worker, failed preparation unwinds there, and normal retirement runs on desktop control after hazard clearance. Offline jobs own activation through release on their calling thread. Only the audio consumer performs live reset and process. Quiescent capture has no live editor bridge.

Cancellation is cooperative between factory calls. The desktop joins outstanding preparation at destruction. A factory synchronously dispatching to that desktop can deadlock shutdown. A slow destructor can block ordinary interaction. A single worker can also delay the newest request indefinitely inside a non-returning factory. These are substantial unresolved risks for external hosting. Require an asynchronous owner-domain lifecycle with explicit completion, bounded queue admission, shutdown draining and a tested cancellation path before admitting thread-affine providers. Do not solve this by detaching workers with borrowed catalog references. Verify stalled construction, active editor close and delayed release under sustained dense edits before advancing PLUGIN-001.

[Windows evidence](../verification/windows-retained-processors.md)
