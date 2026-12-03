# ADR-010 Authorized live transport

**Status.** Implemented for the Windows desktop. See the [runtime reference](../engineering/live-transport.md).

Keep one desktop `Transport`. The workspace's button, keyboard and ruler controls and the IPC gateway share its explicit runtime actions. The typed runtime contract lives beside playback in `kj_audio`. It belongs to the control domain and uses no persistent command, history or project identity allocation.

The callback publishes position, mode and control generation in one lock-free word. A single compare-and-exchange drops a stale callback publication if the control domain paused, stopped, sought, or replaced the plan. The existing hazard protocol retains plan ownership off the audio thread. Device callbacks publish active output metadata and close playback on device loss. Queries use cached project extent and a bounded runtime observation.

Add three exact scopes through optional scoped pairing on live protocol 1. The desktop displays the requested list and approves or denies it as a whole. Project edit and transport control each require their corresponding read scope. Legacy pairing grants project scopes only. Revocation invalidates later requests but lets already admitted playback continue under normal musician control.

Runtime requests share the existing admission queue and use a separate per-grant request high-water mark with the latest exact receipt. A retry of that exact request returns the historical receipt without touching playback. Earlier IDs and conflicting duplicates are rejected. The MCP client reports uncertain delivery and leaves the next action to the musician after observing current state. Replaying a late Stop or Seek with a fresh ID could interrupt a musician's intervening action.

A separate external transport or reusing the persistent command variant would split authority or introduce unrelated project revisions. Audible latency measurement, render and analysis use separate contracts.
