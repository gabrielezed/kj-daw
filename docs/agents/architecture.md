# Ownership and dependencies

An arrow in the table means the row imports the listed dependency. The CMake target graph is the executable record.

| Target | Direct dependencies | Owns |
| --- | --- | --- |
| foundation | C++ standard library | Units, typed IDs, error codes, bounded record parsing |
| project | foundation | Canonical value model, ownership and invariants |
| commands | project, Threads | Serialized edits, base revisions, snapshots and bounded history |
| api | commands | Versioned discovery and text batch adapter |
| platform | foundation, Windows security/I/O and Threads for desktop IPC | Native writer ownership, durability operations, staged replacement and local named pipe |
| persistence | project, platform | Historical project decoders, file loading and recoverable publication |
| audio | project, platform, Threads | Reference synthesis, signal analysis, bounded offline worker and WAV sink |
| headless | api, persistence, audio | Process composition, arguments and exit status |
| desktop (optional) | api, persistence, audio, JUCE GUI basics and audio devices, platform on Windows | Native lifecycle, workspace session host, authorization gateway and transport/device adapters |
| MCP service (separate process) | Official Python MCP SDK, pywin32, live protocol 1 | stdio, musical and runtime schema translation, bounded pipe client, private grant and request lifecycle |

The control domain owns snapshots and commands. An offline renderer reads an immutable snapshot. The desktop control thread prepares a reference plan and publishes to the audio block boundary. The future graph bridge extends this boundary with prepared graph resources. Desktop and MCP are clients of the same operations. Keep DSP, graph, history, assets, transport, plugin hosting and scripting contracts in the relevant specifications until each has a substantive implementation. Split modules further when their required dependency or lifecycle differs.

Extend CMake with narrow direct dependencies. A model or command target may not import a GUI, device, scripting engine or plugin ABI. [System contract](../specifications/02-system-architecture.md)
