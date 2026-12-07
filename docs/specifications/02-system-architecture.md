# System architecture

**Baseline contract for REQ-02 and REQ-03.** Clients compose project values and submit typed operations at a session base. The session owns mutation and publishes immutable snapshots. Storage and offline audio consume values on their owning threads. Error codes distinguish invalid, missing, conflict, limit, format, version, io and history. No module passes a JUCE object across this boundary.

```text
headless / future desktop / future script and MCP
               |
         API / commands -> project -> persisted document and assets
               |
         immutable snapshot -> offline render
               |
         future runtime bridge -> prepared graph -> audio callback
```

**Proposed runtime contract.** Control serializes durable edits. The offline domain runs export, analysis, graph preparation and scripts with cancelable jobs. The communication domain owns client identity, version negotiation and bounded message handling. The real-time domain consumes prepared resources. Transport commands and parameter gestures use bounded typed queues with explicit overflow treatment. Telemetry may be dropped or coalesced with counters. Persistent writes require command validation and acknowledgement.

Acceptance includes builds without a GUI/device SDK, parity through shared operations, and a trace showing that plugin/asset resources are prepared and reclaimed outside the device callback. [Module graph](../agents/architecture.md)

The [provider contract](../engineering/device-providers.md) separates extensible implementations from the generic host, model, persistence and editors. The composition root supplies the immutable catalog. A provider-free core can inspect, validate and edit projects independently of implementations.
