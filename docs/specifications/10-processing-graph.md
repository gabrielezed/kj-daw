# Processing graph

**Proposed contract for REQ-06.** A node declares channel/event ports, block constraints, latency and availability. Chains, instrument paths, sends, returns, sidechains and buses yield causal edges. Compile a stable topological execution order. Reject zero-delay cycles. Model allowed feedback through a declared delay boundary. Buffer reuse follows liveness, prevents cross-worker writes to shared buffers and supports fan-out. Graph updates carry a revision and publish at block boundaries.

Maintain a serial reference executor first. On parallel execution, release ready work after predecessors and measure the critical path. Align shorter branches at each summing point with preallocated delay before considering parallel or anticipative scheduling. A latency change requests a plan rebuild. Anticipative jobs must be invalidated by revision and transport changes and excluded from live-monitored paths. Define deadline miss output and recovery explicitly before shipping. Freeze and bounce consume a revision-scoped plan and store render provenance.

Accept serial/parallel metric parity within declared tolerances, matching impulse alignment across unequal latency branches, defined feedback timing and safe hot swaps under load. Worker wakeup, underrun policy and tail-render limits remain open.
