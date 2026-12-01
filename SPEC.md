# KJ · Product and architecture specification

Draft 0.1 · November 30, 2026. The product vision comes from messages V1–V3 in the *DAW Project Vision* dossier. The current project brief establishes the KJ name, prioritizes Codex, and defers a built-in harness. The proposed contracts provide a testable baseline. Delivery order is in the [implementation plan](docs/implementation-plan.md).

## Full product requirements

| ID | Capability | Musician-facing acceptance test |
| --- | --- | --- |
| KJ-01 | Complete manual production | With the agent disconnected, import a sample, record audio and MIDI, program a pattern, edit in the piano roll, arrange on the timeline, automate an effect, mix, and export. |
| KJ-02 | Shared API for GUI, scripts, and agents | Moving a note through the GUI and the API on equivalent copies produces the same musical diff and undo. Each new musical operation exposes its schema, units, and behavior. |
| KJ-03 | General-purpose musical scripting | A script with loops, functions, conditions, and a seed generates three arpeggios from selected notes. The results remain editable as notes regardless of provider or runtime availability. |
| KJ-04 | External agents through MCP | Given a musical request, Codex discovers the session, mapping, and primitives, prepares an edit, observes the result, and refines it. The producer can stop the operation. |
| KJ-05 | Audible and reversible variants | Create two beat alternatives, compare them in the piano roll and by ear, then import only the accents from one variant. |
| KJ-06 | Observable mixer | The agent measures kick and bass levels and spectra, adjusts gain or sidechain settings in a variant, and repeats the measurements over the same interval. The producer chooses the mix. |
| KJ-07 | Hosting and multicore processing | Two independent chains can run in parallel. The bus output preserves causal ordering, alignment, and latency compensation. |
| KJ-08 | Session continuity | Playback continues if the agent disconnects. Reopening a project identifies missing assets and plugins and supports replacement while preserving clips, routing, and saved state. |

The full DAW gives producers a sample browser, step sequencer, piano roll, arrangement, mixer, and history. Selection suggests a target to the agent. Protected tracks and permissions constrain writes. The interface offers “Audition variant,” “Keep,” and “Discard,” alongside readable musical differences. An integrated agent panel remains a possible extension.

## Canonical model and persistence

The project contains tempo and meter maps, markers, tracks, patterns, clip instances, notes, CC/MPE events, audio assets, instruments, effects, parameters, automation, modulation, buses, and connections. A shared pattern instance distinguishes editing the source pattern from making a local copy. Each object has a stable ID. Track reordering preserves routing and automation references.

Represent musical positions and durations as rational quarter-note units and audio offsets as integer frames at the declared sample rate. Intervals include the start and exclude the end. The engine converts through the tempo map and rounds to the nearest frame at the render boundary. Tempo changes preserve MIDI positions in musical time. Each audio clip declares a time-stretch policy.

The initial project format is a directory with a versioned JSON manifest, revision snapshots, and immutable assets identified by hash. Publish assets and the revision before atomically replacing the current reference. On restart, open the last complete revision. Test migration on a copy, missing references, and readable diagnostics for newer unsupported formats. Selection, playhead, and meters are session state. Save generated material in the project. Persistent scripts can also retain their seed, version, and parameters. Regenerating into a variant preserves manual edits.

## API, transactions, and history

One control service owns writable state. The GUI, test CLI, and MCP bridge use the same versioned catalog of queries and commands. Each schema declares types, units, ranges, permissions, examples, and errors. Broad queries accept a filter, a limit, and a cursor tied to a revision.

Transactions identify the session, variant, base revision, and request ID. The service validates authorization, revision, references, units, and constraints for the entire batch. Success publishes one revision and a diff with object IDs and before-and-after values. Failure discards the batch. An identical replay returns the original result. Reusing its ID with different content raises an error. A stale base returns the current revision and requires a fresh read. Stable errors include `stale_revision`, `protected_object`, `invalid_value`, `missing_asset`, and `session_closed`. Errors identify the affected operation.

Undo and redo operate on a gesture or batch. A checkpoint names an immutable revision. A variant starts from a checkpoint. Selective integration compares a common base, source, and destination. Disjoint changes can merge. Different edits to the same field require a choice. An automated parameter requires its destination plugin. Opaque plugin state is restored as a unit. Previews and exports carry revision, range, and settings. Disk export is a job separate from musical undo.

## Codex integration and scripting

Codex starts the MCP bridge over stdio. The bridge connects to the running KJ service over per-user local IPC. When two projects are open, KJ displays the project name and session for authorization. Connections are revocable and scoped to the project. Agent writes default to a variant, and the musician decides whether to integrate it. The external client may send received data to its provider. Authorization shows what data is exposed. Consent for notes and measurements is separate from consent to share audio.

| Proposed MCP tool | Minimum contract |
| --- | --- |
| `session_context` | Returns the authorized session, revision, tempo, selection, mapping, and permissions. |
| `api_describe` | Searches primitives by domain and returns schemas and examples for the negotiated version. |
| `project_query` | Reads paginated entities and relationships at a specified revision. |
| `script_run` | Runs against a snapshot in preview or apply mode. Preview returns the proposed diff. Apply rechecks the base and records an atomic batch. |
| `revision` | Creates or discards a variant, compares revisions, and integrates selected changes within granted permissions. |
| `render` | Starts a cancellable render for an interval and revision. Returns job ID, status, preview reference, and measurements with units. |

Lua is the proposed runtime, with a musical KJ module for queries, notes, durations, parameters, batches, and seeded randomness. The agent can write a new algorithm per request. An isolated worker receives a snapshot and returns operations to the control service. Allowlist libraries, exclude shell, network, native loading, and direct filesystem access, and bound instructions, memory, time, and batch size. Cancellation or a crash before commit discards pending operations. Offline DSP modules and future extensions declare versions, capabilities, and dependencies. Codex handles reasoning, conversation, and model credentials.

## Audio, measurement, and performance

The control service compiles routing into an immutable execution plan. The engine adopts it at a block boundary and releases old resources outside the callback. Preallocate buffers and workers. Disk access, scripts, heavy analysis, network I/O, and waits on contended locks run elsewhere. Offline rendering and playback share the DSP graph.

For each block, instruments, inserts, sends, buses, and sidechains declare dependencies. Ready branches can run in parallel. Serial chains preserve their order. Cycles require an explicit delay. Plugin-reported latency feeds compensation. Live monitoring and predictable tracks have separate budgets. Freeze, bounce, and anticipatory processing are available where state is reproducible. VST3, CLAP, and AU adapters translate events, exposed parameters, latency changes, and state. Measure plugin isolation against its IPC latency cost.

The agent can request clips, stems, buses, or master output with explicit intervals and sample rates. Start with per-channel sample peak and RMS in dBFS and declare how silence is represented. Extend to true peak, LUFS, transients, FFT, phase, and authorized PCM blocks. Comparisons record initial state, preroll, and tail. Compare deterministic native DSP samples with a declared tolerance. Verify state restoration and measurements using known fixtures for third-party plugins.

At 48 kHz and 128 frames, the nominal budget is about 2.67 ms per block. Benchmarks report hardware, driver, buffer size, graph, per-node cost, p99, maximum duration, underruns, and critical path. Set product targets for latency and load after comparing with the serial executor.

## Open decisions

Confirm release platforms, GPL variant, professional audio backends, and accessibility requirements. Validate time resolution and migrations on real projects, along with runtime limits, plugin portability, and external asset policy. Distributed processing across machines, a marketplace, and a potential subscription harness need separate product decisions.

## Appearance

Default to a bright, white-based interface on first launch. Offer a dark theme, apply changes immediately, and restore the user's choice across launches.
