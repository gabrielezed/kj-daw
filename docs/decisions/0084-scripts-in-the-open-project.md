# ADR-084 | Scripts in the open project and Windows sandbox

Status: implemented, SCRIPT-001 package S4, [#133](https://github.com/gabrielezed/kj-daw/issues/133). Builds on [ADR-083](0083-script-binding-and-linux-sandbox.md). Amends [ADR-008](0008-authorized-local-session-access.md): a grant now carries authority to run scripts. The Windows sandbox still needs an independent review.

**Context.** A client of the desktop can already do every edit one call at a time. The owner decided that a script needs no permission of its own (D6 of the [specification](../specifications/12-scripting-runtime.md)). It must not reach more than its client could, block the desktop or outlive its grant.

**Decision.**

- **A script has exactly the grant of its caller.** `script.run` needs `project.read`, and `project.write` to edit. A device query that reads audio needs `audio.analyze`. The access dialog says that reading and editing include scripts.
- **One run per open project**, on its own worker thread. A second one gets `busy` with the step name and age of the first. `ScriptRuns` in the `scripting` module owns this. It has no JUCE, so Linux tests it.
- **The control thread does what belongs to it** when a script asks: loading a plug-in, listing plug-ins and presets, committing. The script waits, the desktop does not.
- **A commit replays the recorded commands** on the original base as one undo step. Each run is a step of its own, also when two runs share a name.
- **The run ends with its reason to exist.** Revoking, disconnecting, expiry, another project and closing KJ stop its process. The musician can stop any run from the footer.
- **On Windows KJ confines the child before its first instruction.** It is a less privileged app container without capabilities, whose empty profile `KJ.Helper` stays with the Windows user. It inherits only the two pipe ends, belongs to a kill-on-close job of one process and 384 MiB, and may not start processes, make memory executable or call the window system. If any part cannot be set up, no script runs.
- **The larger request limit of 136 KiB belongs to `script.run` alone.** The gateway still refuses other requests above 70 KiB.

**Alternatives.** A separate scope would ask the musician about something that grants nothing new. A queue would start a script on music that its author has not read. A restricted token alone does not block the network. An app container without a profile leaves nothing behind, but Windows refuses to start a process in it.

**Consequences.** System files that Windows opens to every program stay readable inside the container, but there is no way to send them out except the script's own answer. Software that injects code into every process can break the start, which shows as `script_failed`.

**Evidence.** `tests/unit/script_sandbox.cpp` tries files, registry, network, processes, a foreign handle, executable memory and the memory limit with native code in the container. `tests/unit/script_runs.cpp` covers the life of a run. `tools/test-live-session.ps1` runs scripts from another process, with a conflict, a closed grant and Stop.
