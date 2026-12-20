# ADR-036 | Provider-defined semantic operations

Status: accepted by the owner on December 20, 2026 for API-010, from the owner direction of [December 20, 2026](../reference/owner-direction-2026-12-20.md), section 4. Ready for implementation; no code yet.

**Context.** Device programmability today is a type assignment, audio bindings and individual parameter writes (`devices.assign-instrument`, `devices.bind-audio`, `devices.set-parameter`, `devices.reset-parameters`, `inserts.set-parameter`). That covers every current native control, including the whole Sampler ([ADR-035](0035-sampler-editing.md)). Some musically meaningful device actions are not a parameter write: detecting a sample's root note, slicing at transients, building a key map from several assets, capturing an analyzer measurement or applying a preset. Without a generic mechanism they would either stay desktop-only, which breaks Full API Coverage, or be added to the core registry and MCP adapter by name, which breaks ARCH-001.

**Decision.** A provider may declare operations in its descriptor, beside its parameters. The core treats them as data.

- **Identity.** `id` unique within the provider and stable across schemas, versioned with the provider schema. The public name is `device:<provider type>/<operation id>`; clients never construct it from labels.
- **Description.** Label and a one-sentence musical meaning, published in discovery.
- **Target.** The device instance it applies to: an instrument slot (track ID) or a processor insert (channel and slot), and the provider schemas it accepts.
- **Arguments and result.** Typed fields reuse the existing field vocabulary (boolean, integer, continuous, choice, asset ID, tick, asset frame, note) with units, bounds and defaults. Results are typed fields too, so they can be published in discovery.
- **Kind and effects.** `mutation` returns a new device state (parameters, bindings and opaque state of the same provider) and runs as an ordinary command inside a transaction. `query` reads immutable inputs and returns a result without changing the project. A provider may not mutate anything outside its own device state; operations that need other entities compose public operations instead.
- **Preconditions and validation.** Declared in prose for discovery, enforced by the provider's function against the immutable snapshot, raising the standard error codes.
- **Permissions.** A mutation requires `project.write` and takes part in preview, commit, base revision checks and history like any command. A query requires `project.read`, plus `audio.analyze` when it reads audio content. A provider cannot request new scopes.
- **Preview and transactions.** Mutations are pure functions from (device state, resolved immutable resources, arguments) to a new device state. They run in `Session::prepare`, so preview, commit, batch atomicity and failure atomicity are those of the existing path. No side effects, no file or network access, no threads outliving the call, bounded work.
- **Undo and persistence.** The result is ordinary device state: one undo step per changed batch, saved and migrated by the provider schema. Nothing outside the project document needs to persist.
- **Failure.** A failed operation leaves the snapshot unchanged and returns a structured error. Long-running queries use the existing job model (submit, status, cancel, release) of render and analysis.

**Registry and transport.** The API registry gains one generic command, `devices.invoke track:trackId operation:string arguments:string`, and a generic insert form, with arguments encoded as typed `name=value` pairs using the existing parameter encoding. Discovery lists each provider's operations under its instrument or effect type. The MCP adapter needs no new tool: `kj_discover_operations` reports the operations and `kj_preview_transaction` and `kj_commit_transaction` invoke them by name. Query operations use one generic `devices.query` read. Adding a provider operation then requires only provider, verification and registration changes, as ARCH-001 requires.

**Not exposed.** Private C++ functions, DSP internals, arbitrary code and anything not declared in the descriptor. Third-party native providers stay explicitly trusted at the composition root; this ADR adds no code loading.

**Sampler evaluation.** None of the current Sampler controls needs a semantic operation. An exact source-frame window is a parameter write with `100 × frame / frames` (frames from `assets.list`), which snaps to the exact frame and is verified for arbitrary lengths in `[coverage]`. Interdependent loop bounds are one atomic batch of two writes in any order: since DEVICE-002 the provider's cross-field rules apply to the final state of the batch. Candidates once implemented: root-note detection and transient slicing (query plus parameter writes or a mutation), multi-sample key maps, and preset application. Filters, choke groups and stereo output are parameters of a future retained sampler and need no operation.

**Alternatives.** A static MCP tool per device or per parameter was rejected by the owner direction as an unbounded inventory. Exposing provider callbacks over the wire was rejected: it would expose implementation details and bypass transactions. Letting operations mutate arbitrary project entities was rejected because it would make providers part of the command layer and break history guarantees.

**Consequences.** `InstrumentProvider` gains an optional operation table, the catalog validates it and charges it to the discovery budget, and the generic editor may offer operations as buttons without knowing their identity. A second provider declaring an operation must need no core change; that is the acceptance test, together with preview, commit, undo, reopen and an independent MCP client.

**Reconsider** when scripting (SCRIPT-001) defines its own extension contract, which should consume the same operation descriptors rather than a parallel inventory.
