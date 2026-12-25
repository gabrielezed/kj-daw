# ADR-085 | Lua 5.5 in one process per run

Status: accepted by the owner with the [specification](../specifications/12-scripting-runtime.md) (D1, D2), S1 implemented, SCRIPT-001, [#133](https://github.com/gabrielezed/kj-daw/issues/133). Replaces the scripting part of [ADR-005](0005-scripting-and-mcp.md).

**Context.** A script is untrusted, can run forever and must leave KJ and the project intact. Section 13 of the specification measured the candidates.

**Decision.**

- **PUC Lua 5.5.1**, fetched with a pinned SHA-256. Upstream fixes made after the release are separate files in `third_party/lua/patches`, each naming its commit. A release that includes them replaces them.
- **One process per run.** `kj-script` holds Lua and the frame codec. It links no KJ library, takes no arguments and gets an empty environment and two private pipes.
- **Lua is compiled as C++.** Its errors are then exceptions, and the bindings can hold C++ objects. An exception that is not a Lua error ends the process, because Lua would let a script catch it.
- **The child knows no operation.** KJ sends the dotted names of the functions under `kj`, and the child calls them by index. New operations need no change in `kj-script`.
- **Two clocks.** An instruction hook ends the script at its limit and reports the line. A watchdog thread in KJ kills the process 250 ms later. Nothing else stops a long pattern match, a finalizer that never returns or a blocked pipe.
- **KJ distrusts the child.** It checks frame size, value count, nesting, types and function index. An invalid frame ends the run with `script_failed`.

**Alternatives.** Luau, Lua 5.4 and an in-process runtime are compared in the specification. Compiling Lua as C uses `longjmp`, which skips C++ destructors.

**Consequences.** Every build needs git, for the patches, and fetches Lua when it configures for the first time. Each run costs a process start. A second thread exists during a run, asleep until a deadline. The system sandbox came later: the Linux filter with S3 ([ADR-083](0083-script-binding-and-linux-sandbox.md)), the Windows AppContainer with S4. **No client runs a script without it.**

**Patches left out.** `9c85631e` and `1ef81bdd` repair table code that 5.5.1 does not have, and `4510575c` matters only with it. `84f4a376` and `750892d8` concern the C89 number reader, and `564aab76` the `io` library, which KJ does not compile. The upstream bug page could not be opened from the build container, so the selection follows the commit history of the official repository up to December 16, 2026.

**Reconsider** a ready process if starting one takes more than 200 ms on Windows.

**Evidence.** `tests/unit/script_frames.cpp`, `tests/unit/script_run.cpp`.
