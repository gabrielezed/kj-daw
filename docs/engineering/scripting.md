# Lua scripts

A script is one Lua 5.5 program that edits and reads a project through the public operations and queries. The [specification](../specifications/12-scripting-runtime.md) is the contract. `kj-headless` runs scripts on Linux and Windows, and the desktop runs them for a client with the [`script.*` methods](live-protocol.md). An agent uses the MCP tool [`kj_run_script`](mcp.md#tools-and-recovery).

```text
kj-headless script PROJECT SCRIPT.lua OUTPUT [--args JSON] [--seed N] [--report]
kj-headless script PROJECT SCRIPT.lua --preview [--args JSON] [--seed N]
kj-headless discover-script > kj.lua
```

`OUTPUT` is a new file and appears only when the script succeeds. `--preview` and `--report` print a JSON report. `discover-script` writes type annotations for editors that use the Lua language server.

## Writing one

```lua
local bar = 4 * kj.ppq
local track = kj.tracks.add{ name = "Hats" }
local clip = kj.clips.add{ track = track, name = "Hats A", start = 0, length = 4 * bar }
local notes = {}
for step = 0, 4 * 16 - 1 do
  notes[#notes + 1] = { step * bar // 16, 90, 42, math.random(60, 100) }
end
kj.midi.add_notes{ clip = clip, notes = notes }
return { track = track }
```

- Names are those of discovery with `_` for `-`. An operation takes one table and returns its main ID and a receipt with every created ID.
- Fields are checked, never guessed. Use `//` or `math.floor` for ticks.
- IDs are integers. Fields also take the text form of an ID, as clients pass it in `args`. Convert it with `math.tointeger` before you compare it with the `id` of a row.
- `end` is a Lua keyword, so the field of the range operations is written `["end"] = 1920`.
- A device value is a number in the unit of its parameter, `true`, `false` or text such as `"120hz"`.
- `kj.query.<kind>{...}` reads what the script has changed so far. Its rows go back into an operation as they are.
- `pcall` returns an error table with `code`, `message`, `operation`, `field`, `expected`, `received` and `line`. A failed operation changes nothing.
- The same source, arguments, seed and project give the same result. There is no clock, file or network.

## In the open project

- A script has the permissions of its client and no more. `mode` is `check` (compile only), `read`, `preview` or `commit`.
- One script runs at a time. The footer shows its step name, its `kj.progress` and **Stop Script**. Editing and playback go on.
- A commit is one undo step. If the project changed since the script started, it gets `conflict` and nothing changes.
- `kj.query.selection()`, `kj.query.plugins()` and `kj.query.presets{ type = ... }` exist only here.
- `kj.query.library{ text = ..., folder = ... }` lists the sounds of the [sample library](../decisions/0115-sample-library.md) with their tags. `text` takes the [filters](live-protocol.md#library-filters) too. It and `kj.assets.add_from_library` need the `library.read` permission.

## In the code

| Part | Place |
| --- | --- |
| Lua, values, limits inside the process | `apps/script-host/runtime.cpp` |
| Linux sandbox | `apps/script-host/sandbox.cpp` |
| Windows sandbox | `modules/platform/child_process.cpp` |
| Process, deadlines, checked frames | `modules/scripting/script_run.cpp` |
| `kj` table, candidate, report | `modules/scripting/script_project.cpp` |
| Runs of an open project | `modules/scripting/script_runs.cpp` |
| Live methods | `dispatch_script` in `modules/ui/core/LiveSession.cpp` |
| Annotations | `modules/scripting/annotations.cpp` |

A new operation or project query appears in Lua without further work. A client adds its own reads, such as the selection, and loads devices through `script::Hooks` or `script::RunRequest`.

The song of the specification, 21 tracks and 10,752 notes, took 91 to 117 ms from start to report in a Debug build on a cloud container. This is not evidence for Windows or a release build.
