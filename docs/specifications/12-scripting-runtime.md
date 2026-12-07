# Scripting runtime

Scripts will use canonical commands and descriptor-based discovery for musical devices. Provider installation and native code loading require separate extension and authority contracts. [Device contracts](../engineering/device-providers.md)

**Proposed contract for REQ-08.** A script receives a revisioned query view, typed primitives, explicit parameters, a controlled random seed and a capability-limited command builder. Its output is a preview or a commit proposal against the recorded base. User edits during execution produce a conflict on publication. Materialized output remains editable when the runtime is absent. Persist script source, runtime identity, parameter values, seed and output correspondence when the musician chooses a reusable script.

Evaluate Lua 5.4 first alongside a restricted JavaScript runtime and an isolated Python worker. Compare expressive general-purpose control flow, collection/math bindings, generated type stubs, debugging, thread/process packaging, reproducibility and cancellation. Lua offers allocator and instruction hook seams; hooks alone do not constrain native calls or OS access. Open only allowlisted libraries, apply OS-level isolation, bound wall-clock/CPU/instructions/memory/output/command count, and deny ambient filesystem/network. Define deterministic PRNG and library versions independent of the host.

Accept sandbox denial of filesystem and network, termination of runaway tasks, no publication after cancellation, reproducibility from the same seed and unchanged audio playback during a worker crash. Runtime and platform isolation mechanism remain open.
