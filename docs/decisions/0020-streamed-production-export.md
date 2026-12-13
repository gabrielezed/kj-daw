# ADR-020 Streamed production WAV export

The audio module prepares a bounded immutable production occurrence plan and processes blocks in increasing absolute frame order. Retained PCM and WAV publication consume the same interleaved PCM16 blocks and over-range counts. Live playback also uses the production mixer and occurrence plan. Current providers own immutable resources and reconstruct note blocks at the requested note-relative offset. Historical reference mono retains its compatibility processor and summation order.

The plan keeps prepared notes and a tail-end interval tree across the admitted timeline. Its allocations scale with expanded placement and note counts. The mixer visits intersecting tree branches and indexes only occurrences that intersect the current block. An occurrence occupies at least one frame. At most 64 simultaneous voices therefore bound a 256-frame block to 16,384 intersecting occurrences, including short successive notes. Block entries hold 32-bit schedule indices and 16-bit local links. Stable chronological order within each track and track order within the master preserve deterministic summation. Prepared plans support 262,144 sounding occurrences for live playback and local export. Retained rendering keeps its 8,192-note admission bound.

The audio module owns sequential rendering, PCM conversion, RIFF layout and local export admission. The platform module owns path identity, destination coordination, staging, durability calls and native publication. Desktop and headless select the destination and authorize replacement. Transactions, the persisted project model, the live callback and MCP have no local export path authority.

A streaming context can retain processor instances for the life of an export and advance them chronologically. The current native occurrence contract needs no such instance. PLUGIN-001 requires a separate lifecycle contract and real-time verification covering stateful preparation, ordered events, seek/reset and worker-side retirement.

[Local export contract](../engineering/production-export.md) · [Hosting prerequisites](../specifications/11-plugin-hosting.md)
