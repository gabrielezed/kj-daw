# ADR-083 | Script binding and Linux sandbox

Status: implemented, SCRIPT-001 package S3, [#133](https://github.com/gabrielezed/kj-daw/issues/133). Builds on [ADR-085](0085-lua-script-process.md) and [ADR-082](0082-shared-typed-operations-and-queries.md).

**Context.** S1 runs Lua without a system sandbox, and S2 gives the core candidates and typed operations. A client needs both joined, and may only run a script that the system confines.

**Decision.**

- **The binding is generated from the registries** of operations and queries when a run starts. No function is written by hand, so Lua cannot miss an operation or drift from it. `kj-script` still knows only names and indexes.
- **`scripting` depends on `api`.** Clients call `run_on_project` with a snapshot and get a report, the recorded commands and the candidate. Only they publish. Hooks add what the core does not have: the selection, loading a device and progress.
- **On Linux the child confines itself** before it reads the program. Resource limits come first, then a system call filter. It allows reading descriptor 0, writing descriptor 1, memory without execution, time and exit. Any other call kills the process.
- **No sandbox, no script.** `isolation_available` is false on macOS until its port. Windows followed with S4 ([ADR-084](0084-scripts-in-the-open-project.md)). Clients refuse to run there. A child that cannot set up its filter exits before it takes a script.
- **1,000 caught errors end the run**, because every failed command replays the candidate.

**Alternatives.** A filter set by KJ between fork and exec would also have to allow the program loader. Landlock and namespaces need newer kernels or rights that a user may lack, and add nothing once no file or socket call is allowed.

**Consequences.** A new version of the C library can need another call, which shows as `script_failed` in every script test. Sanitizer builds run the child without the filter, because their runtime needs many more calls. The filter itself is tested there by a program without sanitizers.

**Evidence.** `tests/unit/script_project.cpp` compares every operation in Lua with a text batch and reads every query. `tests/integration/sandbox_probe.cpp` tries files, sockets, processes, signals and executable memory from inside the filter with native code.
