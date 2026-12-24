# Why can two renders of one revision sound different?

- ID: render
- Category: system
- Scope: Profiles, immutable jobs and WAV publication
- Reviewed: b1fec5aa0fd391a1db218a954412c4197c60a605
- Implementation: implemented
- Evidence: [Long WAV](../verification/windows-production-export.md) and [candidate isolation](../verification/windows-vst3-instruments.md) exercise different budgets. [Routing checks](../verification/windows-routing.md) cover the serial subset. [Windows history and sampler checks](../verification/windows-musical-history.md) cover the independent client.
- Sources: [Render](../../modules/audio/render.cpp), [ADR-020](../decisions/0020-streamed-production-export.md), [profiles](../engineering/render-analysis.md)
- Related: [Playback](playback.md) · [Clients](clients.md)
- Limits: A retained analysis job has tighter limits than local export.
- Open: What range pre-roll and tail rules will stateful bus effects need?
- Currency: current

## Explanation

First compare session, revision or candidate, profile, sample rate, range, tails and available catalog. The historical headless and wire default is reference mono. It follows MIDI through a compatibility instrument. To hear assigned instruments and mixer use headless --stereo, wire revision-stereo or candidate-stereo, or MCP production-stereo. The desktop exports production stereo.

Live transport, production feedback and streamed export converge on [mix_stereo](../../modules/audio/playback.cpp). They share processing logic while retaining separate mutable state. A candidate can be measured against the original without replacing the playing project. Checkpoint pending editor changes before desktop admission. Later edits cannot retarget an admitted export.

The [arrangement extent](../engineering/timing-maps.md) includes clips and whole patterns. Full production output includes prepared tails even beyond that final tick. A bounded analysis request can reject a song longer than 120 seconds even when [streaming to local WAV](../engineering/production-export.md) succeeds. Compare matching sample windows and channel order before diagnosing DSP drift. Keep publish and cancel results separate from measured peaks.

Production stereo includes [prepared routes](../../modules/audio/playback.cpp), including the optional parallel send. Unavailable inserts pass through. Reference mono cannot verify their contribution.

[Effect preparation](../../modules/audio/processor_track.hpp) sums serial insert tails along each track, group and master path and takes the longest path, capped at ten seconds in total. Unknown tails consume the cap and are reported as truncated. A WAV export then follows the audible tail up to 60 seconds ([ADR-070](../decisions/0070-audible-effect-tails.md)). Reported effect delay is compensated. Renders drain D extra frames and report `compensationFrames`.

Check the source identity too. A historical render carries its immutable checkpoint ID alongside the current base revision. A hypothetical edit also carries a candidate ID. [Historical jobs](../specifications/08-version-control.md#live-musical-history-v1) leave current music untouched.
