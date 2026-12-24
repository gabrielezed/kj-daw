# ADR-071 | Tools listed before approval

Status: proposed, implemented for [#155](https://github.com/gabrielezed/kj-daw/issues/155). Amends [ADR-045](0045-native-mcp-worker.md).

**Context.** `kj-mcp` published five tools, then added the rest after the musician approved and sent `notifications/tools/list_changed`. Several clients read the list only once, so an approved session had no tools to work with.

**Decision.**

- **The worker ships the description of the desktop it was built with.** `shipped.json` holds every live method with its permission and typed fields, history actions and render profiles. The same code that publishes a connected desktop's tools turns it into the list a client sees at the start.
- **One source.** The method table moved from the live session into `modules/ui/core/LiveMethods.hpp`, which compiles on every desktop platform. `KJ --write-live-tools PATH` writes the file, and the `live-tools-shipped` test fails when it differs. The Go inventory test finds a changed tool set without a desktop build.
- **The connected desktop wins.** After approval its own discovery replaces names, arguments and descriptions. Shipped tools it does not offer stay listed and only explain why.
- **Errors lead the agent.** Before approval a call returns the connection state as its code, as before, and a message with the next step. A tool that needs a missing scope returns `permission` with `required` and `granted`. A tool unknown to this desktop returns `method`. None of them reaches the project.

Permissions do not change. The desktop checks every call, whatever the client can see.

**Alternatives.** A fixed tool that calls any KJ tool by name keeps the list small, but gives the client no argument help and turns every approval prompt into the same tool. Asking the desktop before approval would publish its description to unapproved programs.

**Consequences.** Clients that read the list at the start spend tokens on all tools before a session exists. With a different desktop version, a client that never lists again keeps the shipped arguments, and argument errors name the accepted fields.

**Reconsider** if clients reliably follow list changes, or if the list grows beyond what clients accept.

**Evidence.** `TestToolsListedOnce` and `TestScopedPairingAndLoss` in the worker, and `tests/mcp/conformance.py` with an independent client. Codex and Claude Code still need an owner check with one approval.
