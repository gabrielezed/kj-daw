# Retained processor lifecycle

[ADR-022](../decisions/0022-processor-lifecycle.md) extends [ADR-021](../decisions/0021-retained-processors.md). An instance belongs to one context. A schedule owns its processor leases. Mixer publications share a schedule, structural replacements own new schedules. Independent audition, render and export never borrow live DSP.

| Operation | Domain and rule |
| --- | --- |
| Snapshot, admission, publication and withdrawal | Desktop control. Jobs retain immutable source and catalog references. Registered descriptors must outlive the domain. |
| Construct with restored state, activate | Each flag independently selects the designated owner or the preparing caller. Throwing activation must unwind its own partial changes. |
| Prepare | Preparing worker with stop token between construction and activation. Check cancellation around synchronous stages. |
| Process and reset | Single live callback or sequential offline consumer per instance. No dispatch, waiting, allocation or last owning reference in live processing. |
| Optional capture | After final hazard, before deactivation, on owner when declared, otherwise retirement worker. |
| Deactivate, destroy | Each independently uses owner when declared or retirement worker. Each successful activation gets one deactivation. Every acquired instance gets one destruction, including discarded results. |
| Without a domain | Flexible providers only. Caller handles setup and synchronous release off callback. An owner requirement fails explicitly. |

## Coordination

Reserve one of 384 slots ([ADR-064](../decisions/0064-instruments-edited-in-place.md)) before construction. Refuse excess work. Owner calls and releases use preallocated queues. A timer processes up to eight stages per service, alternating waiting calls and releases when both exist. Calls run outside the queue lock. Cancellation unlinks an unclaimed call. A claimed call rechecks stop and keeps its borrowed arguments until completion. Worker-safe retirement runs serially on a separate thread. Remaining owner stages return to the timer. These are count bounds. A mandatory owner call can still stall the UI.

One schedule worker coalesces changes to the latest desired snapshot. A separate preview worker has one latest successor. Check source, request generation, pattern, rate and device generation before use. Workspace replacement explicitly invalidates pending work. A restart changes device generation even at the same rate. A previous compatible publication can continue during replacement. See [runtime behavior](live-transport.md).

The callback protects the offered publication, rechecks pointer and serial, then uses it. Control collects retired publications only after hazard clearance. On a rejected output block the samples are silenced. Retained DSP has already consumed that input. For continuous same-schedule playback the internal frame advances, including across mixer changes. This can leave a silent interval. A new schedule or discontinuous cursor request resets the frame and invalidates each lane's next position. The exception is a schedule that continues the previous one: devices that both contain keep their state, and held notes of instruments with `in_place_changes` carry over ([ADR-064](../decisions/0064-instruments-edited-in-place.md)). Pause preserves consumed state, seek and replay reset, and wrap resets at the boundary. Earlier voices and tails are lost on reset. Use offline pre-roll for reconstructed excerpts.

Capture pauses and withdraws the schedule. A receipt becomes complete after validation or failure. Only a current generation on the same device outside close can yield immutable state. The caller must retain source identity and base revision and submit any persistent change through normal commands. No editor bridge ships here.

## Ordinary close

After dirty-project handling, disable interaction and close admission, revoke live access and request job cancellation. Stop intent and preview, request preparation stop, remove the callback and withdraw the plan. Cancel local export. Keep the message loop and export completion path alive. Service owner calls, collect withdrawn publications and drain workers, jobs and releases until all are idle and export completion has returned. Then continue closing and destroy the domain. A headless host supporting affinity must provide equivalent owner service and lifetime.

Only cooperating providers have this completion guarantee. A synchronous factory, owner operation or teardown cannot be forcibly interrupted. Never abandon a thread with borrowed data or unload its module. An external watchdog can terminate a disposable process. Production crash or hang containment requires process isolation.
