# Processing graph

**Implemented initial serial path.** MIDI occurrences feed the assigned instrument. Track output passes through gain, pan, mute and solo, then its parent track, a group or the master sum and gain. Float processing has headroom up to the device or PCM16 clamp. The immutable occurrence schedule and prepared mix are published separately from mutable callback scratch and meters. [ADR-015](../decisions/0015-native-track-processing.md) and the [production contract](../engineering/native-production.md) specify ownership and compatibility.

**Proposed contract for REQ-06.** A node declares channel/event ports, block constraints, latency and availability. Chains, instrument paths, sends, returns, sidechains and buses yield causal edges. Compile a stable topological execution order. Reject zero-delay cycles. Model allowed feedback through a declared delay boundary. Buffer reuse follows liveness, prevents cross-worker writes to shared buffers and supports fan-out. Graph updates carry a revision and publish at block boundaries.

Maintain a serial reference executor first. On parallel execution, release ready work after predecessors and measure the critical path. Align shorter branches at each summing point with preallocated delay before considering parallel or anticipative scheduling. A latency change requests a plan rebuild. Anticipative jobs must be invalidated by revision and transport changes and excluded from live-monitored paths. Define deadline miss output and recovery explicitly before shipping. Freeze and bounce consume a revision-scoped plan and store render provenance.

Accept serial/parallel metric parity within declared tolerances, matching impulse alignment across unequal latency branches, defined feedback timing and safe hot swaps under load. Worker wakeup, underrun policy and tail-render limits remain open.

[Local export](../engineering/production-export.md) and retained analysis consume sequential PCM from the serial production mixer. The sink owns output retention and finalization. A [retained processor lifecycle](11-plugin-hosting.md#retained-processor-prerequisites-for-plugin-001) is required before stateful external processors enter this path.

## ROUTE-001 serial subset

[ADR-024](../decisions/0024-serial-routing.md) defines the implemented order, limits, identities, silence, removal and read compatibility rules. [Execution](../../modules/audio/playback.cpp) combines prepared kernels with [retained processor lanes](../decisions/0029-processor-effects.md) on tracks, groups and master before their respective gains, uses at most 16 fixed stereo group blocks and publishes the mix with its compatible schedule. Track and master coefficients use existing ramps. Sends, bus gains, bypass and routing replace at block boundaries without crossfades. The broader graph remains proposed. [Verification](../verification/windows-routing.md)
