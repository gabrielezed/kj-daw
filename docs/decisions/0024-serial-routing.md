# ADR-024 Bounded serial stereo routing

Accepted engineering contract for ROUTE-001. [ADR-076](0076-several-sends-per-track.md) replaces the single send per track with a list. [Graph](../specifications/10-processing-graph.md) and [ownership](0022-processor-lifecycle.md) govern execution. RT-001 evidence covers hazard publication, cancellation and retirement on tested endpoints only. No endurance or physical glitch claim follows.

## Representation and admission

Format 8 adds group, route and insert records. Read formats 1–7 with no groups, slots or sends and direct output. Preserve originals on migration. Group and slot IDs share the monotonic entity allocator with tracks. A channel address selects a track or group by that unique ID. Destination zero means master for output and disconnected for send. Groups have only a master edge. This makes feedback and group sends unrepresentable. Reject dangling references, including deletion of a referenced group. Removing a channel removes its owned slots. A batch can disconnect references before deletion. A track may also play into its parent ([ADR-091](0091-a-parent-track-carries-its-children.md)).

Limit to 16 groups, eight inserts per channel and 512 total (128 before [ADR-090](0090-one-copy-of-each-recording.md)). Track order then group creation order determines summation. Process stereo inserts in stored order before gain. Duplicate native mono before inserts and apply existing equal-power coefficients. Preserve retained stereo balance. Mute and track solo gate both paths after processing. An independent post-pan send may intentionally double a main destination. Measure track peaks before branching and group peaks after group gain, then apply master gain. Keep float headroom until the sink.

## Execution

Compile a fresh immutable mix alongside the existing instrument schedule. Changes to edges and slots replace the mix without reconstructing compatible instrument leases. Device epoch, publication and retirement follow the existing live plan. Use fixed stereo scratch per group. Only admit static, stateless, zero-latency, silence-preserving, zero-tail kernels with one bounded integer control and a nonthrowing preparation function. Bypass and unavailable providers pass through. Preserve type, value and slot ID. Reject unsupported values for known effects on edit. No callback construction or shared mutable effect state. Independent renders prepare their own plans. Stateful processors require a future lease and tail contract. Avoid a general scheduler and mutable callback graph.

API 1 gains a separate routing discovery profile. Older profiles retain their inventories. New commands use the same checked transactions, preview, history and permission paths. The project remains the authority for queries and UI.
