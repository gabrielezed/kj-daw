# Lua scripts

A script is one Lua 5.5 program that edits and reads a project through the public operations and queries. The [specification](../specifications/12-scripting-runtime.md) is the contract. `kj-headless` runs scripts on Linux and Windows, and the desktop runs them for a client with the [`script.*` methods](live-protocol.md). An agent uses the MCP tool [`kj_run_script`](mcp.md#tools-and-recovery). Packaged `kj-headless` and `kj-script` programs, the `kj-headless` skill and four file-based audio examples are described in the [headless audio guide](headless-audio.md).

```text
kj-headless script PROJECT SCRIPT.lua|saved:NAME OUTPUT [--args JSON] [--seed N] [--save NAME] [--report] [--overwrite]
kj-headless script PROJECT SCRIPT.lua|saved:NAME --preview [--args JSON] [--seed N] [--save NAME]
kj-headless discover-script > kj.lua
```

`OUTPUT` is refused with `conflict` when it already exists unless `--overwrite` is passed, and appears only when the script succeeds. `--preview` and `--report` print a JSON report. `discover-script` writes type annotations for editors that use the Lua language server.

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

## Listening

A script can hear its own changes and search for a result ([ADR-132](../decisions/0132-scripts-that-listen-and-stay.md)):

```lua
local gain = 0
for _ = 1, 3 do
  kj.master.set_gain{ gain = gain }
  local heard = kj.analyze{ section = "Chorus", analyzers = { "loudness" } }
  local off = kj.args.target - heard.whole["loudness.integratedLufs"]
  if math.abs(off) < 0.1 then break end
  gain = gain + math.floor(off * 100 + 0.5)
end
```

- `kj.analyze{...}` measures the music now. `kj.render{...}` returns a number, and `kj.analyze{ render = a, compare = b }` measures the difference of two renders of one range.
- `kj.analyze_tracks{...}` gives `rows` with `kind`, `id`, `name`, `whole` and `sections`. A value that does not exist, such as the loudness of silence, is `nil`.
- A run makes at most 16 renders. Their time does not count as time of the program.
- In the open project these functions need the scopes `audio.render` and `audio.analyze`.

## Keeping a script

KJ forgets a program after its run. Give `--save NAME`, or `save` in `kj_run_script`, only to one that will be used again, such as a randomizer or a generator. The project then keeps its source, arguments and seed in the same undo step as the music, and `script_results` lists what the run made. The same name replaces the earlier program.

- Run it with `saved:NAME` or `saved`. Its arguments and seed hold unless you give others.
- `require("Name")` loads another saved script as a module, once for each run. Store a module with `scripts.add`, because its table of functions cannot leave a run of its own.
- Read `scripts`, `script_text` and `script_results`. Edit with the `scripts.*` operations.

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
| Renders and measurements of a run | `modules/scripting/script_listening.cpp` |
| Runs of an open project | `modules/scripting/script_runs.cpp` |
| Live methods | `dispatch_script` in `modules/ui/core/LiveSession.cpp` |
| Annotations | `modules/scripting/annotations.cpp` |

A new operation or project query appears in Lua without further work. A client adds its own reads, such as the selection, and loads devices through `script::Hooks` or `script::RunRequest`.

The song of the specification, 21 tracks and 10,752 notes, took 91 to 117 ms from start to report in a Debug build on a cloud container. This is not evidence for Windows or a release build.
