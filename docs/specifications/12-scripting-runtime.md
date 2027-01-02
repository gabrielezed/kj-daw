# Scripting runtime

**Status: contract for REQ-08, SCRIPT-001, approved by the owner on December 23, 2026. The owner started development on December 24, 2026. Implemented: S1 to S7.** Owner direction of [December 20, 2026](../reference/owner-direction-2026-12-20.md) makes general-purpose musical scripting strategic priority 2. On December 23, 2026 the owner chose Lua and asked for this extended specification.

A client sends one Lua program. KJ runs it in an isolated process against a private candidate of the open project, then previews or commits the result as one undo step. The script uses the operations and queries that already exist. It is a real programming language, never a catalogue of genre generators or macros.

Read with the [API](05-universal-api.md), [transactions](06-command-and-transaction-model.md), [security](16-security-model.md) and [MCP](13-mcp-and-agent-protocol.md) contracts. Host behavior below was read from `main` at 30d2a2c.

## 1. Why agents build their own bridge

Agents that compose in KJ start `kj-mcp` a second time from a Python script and talk to it over stdio. The musician must then approve a second connection. The agent does this because the MCP route alone cannot carry an algorithm:

| Limit today | Effect | Evidence |
| --- | --- | --- |
| Every note passes through the model as text | The 10,768 notes of the prototype song are about 220 KB of JSON. The script that generates them is 1 KB | section 13 |
| 1,024 bytes per record, 64 commands per batch | About 55 notes per record, so that song needs 196 records and at least four commits | `max_record_bytes`, `batch_limit` in `modules/ui/core/LiveSession.cpp` |
| 8,192 created IDs per transaction | The same song cannot be one transaction at all | `creation_limit`, same file |
| No references inside a batch | Adding a track, a clip and its notes takes three round trips | [skill recipe](../../services/mcp-worker/skills/kj-daw/SKILL.md) |
| No loops, conditions or arithmetic | Any transformation of existing notes is computed outside KJ | — |

Raising the limits would fix two rows. A script fixes all five, and works in clients that have no shell or Python.

## 2. Scope

| Included in version 1 | Later or excluded |
| --- | --- |
| Every operation of the public registry, including future ones, without script changes | Import, save and export: they need a musician's confirmation |
| Every project query, answered from the candidate | Transport control: it is not transactional |
| Pure computation: tables, functions, closures, coroutines, seeded randomness | Packages with manifests and distribution ([SDK](17-extension-sdk.md)) |
| Preview, render of a previewed run, commit, cancel. Rendering and analysis inside a script, saved scripts and modules (section 12) | A script that starts by itself |
| MCP, live session and `kj-headless` | Real-time DSP, MIDI effects or user interface in Lua. Never on the audio thread |

## 3. Decisions

| ID | Decision | Reason |
| --- | --- | --- |
| D1 | **PUC Lua 5.5.1** | Section 4 |
| D2 | **A separate process per run**, `kj-script` | Hooks alone did not stop every runaway script (section 13), and 5.5.1 has open memory-safety bugs. A process can always be killed, and a crash cannot take KJ with it |
| D3 | **KJ owns the candidate.** The process holds only the Lua state and asks KJ for each operation or query | Domain rules, VST3 descriptors and audio stay in one place. The sandbox needs no project file, asset or plug-in |
| D4 | **The run produces an ordinary list of commands**, committed through `Session::commit` | Preview, base revision, atomicity, undo and persistence apply unchanged |
| D5 | **Bindings come from the registry.** No operation is named by hand in script code | A new operation is scriptable at once and coverage cannot drift |
| D6 | **No new permission scope and no second approval.** A run has exactly the grant of its caller | A script can do nothing that the same client could not do call by call |
| D7 | **One MCP tool**, `kj_run_script` | Small tool list. Details stay in discovery |

[ADR-085](../decisions/0085-lua-script-process.md) records D1 and D2. [ADR-084](../decisions/0084-scripts-in-the-open-project.md) records D6 and amends [ADR-008](../decisions/0008-authorized-local-session-access.md), which gave a grant no script authority.

## 4. Runtime choice

| | Lua 5.4.9 | **Lua 5.5.1** | Luau 0.748 |
| --- | --- | --- | --- |
| Maintenance | [Last 5.4 release](https://lua.org/versions.html), August 2026 | Current series, August 2026 | Frequent releases |
| Reproducible table order | New hash seed in every process: five runs gave five orders | Host passes the seed to `lua_newstate`: five equal orders | Not tested |
| Integers | 64-bit integers | 64-bit integers | The prototype's `1 << 20` is a syntax error |
| Stops a loop of `pcall` | Only with the fix in section 8 | Only with the fix in section 8 | Yes |
| Stops a runaway pattern match | No | No | Yes |
| Prototype program size, not stripped | 311 KB | 329 KB | 2.2 MB |
| Evolution kernel, best of three | 19.1 ms | 16.3 ms | 21.0 ms |

Speed does not decide: all three finish realistic work in milliseconds. Luau has the better [in-process sandbox](https://luau.org/sandbox), but it is a dialect, and KJ needs the process boundary anyway. Agents write standard Lua, and 5.5 is the maintained version of it. Ticks and IDs are integers, which Lua keeps exact.

Consequences of 5.5 for script authors: a loop variable is constant, so `for i = 1, 3 do i = i + 1 end` does not compile. The compiler message says so.

Upstream lists [12 known bugs for 5.5.1](https://lua.org/bugs.html). At least three can corrupt memory. S1 carries the upstream fixes that apply as separate patches, lists them in the third-party notices, and drops them when a release includes them. Pin version and SHA-256 as for Catch2. Lua is MIT licensed, which is compatible with AGPLv3. JavaScript and Python were not measured, because the owner settled the language.

## 5. Architecture

```text
 agent -> kj-mcp -> live session ---+
 kj-headless script ----------------+--> ScriptRun (KJ, worker thread)
                                         |  immutable snapshot at the base revision
                                         |  Candidate: apply one command, query, check
                                         |  recorded command list, limits, deadline
                                         +--- private pipes, typed frames ---> kj-script
                                         |                                     Lua 5.5, no OS access
                                         v
                            preview receipt | candidate render | Session::commit
```

- A new `scripting` module holds `ScriptRun` and the binding tables. It depends on `api` and `commands`. The frame codec is its own `script_protocol` module, because both ends use it. Those modules never depend on scripting.
- A new `script-host` application builds `kj-script`: Lua, the frame codec and nothing else. It has no JUCE, no project code and no provider code. It ships beside `KJ.exe`, and KJ starts it by absolute path.
- The audio callback is untouched. A run uses one KJ worker thread, one child process and a watchdog thread that sleeps until a deadline.
- KJ treats the child as hostile. It checks frame size, types, ranges and call order again, and answers one call at a time. A malformed frame ends the run.

### 5.1 Candidate

`Session` copies the whole project for each commit, so one `Session::commit` per script call costs 0.25 ms on an existing song and grows with the project. S2 adds a `Candidate` to `commands`, built from the code that `Session::prepare` already uses:

- `apply(command)` changes one private project copy and returns the created IDs. `finish()` runs the deferred device rules and `validate`.
- IDs come from the allocators of the base project. A later commit on the same base therefore gives the same IDs. The prototype confirmed equal projects after replay.
- A failing command can leave a partial change, for example a cloned source without its clip. After a failure KJ rebuilds the candidate by replaying the accepted commands. The script can then catch the error and continue.
- Structural rules are checked at the end, as in a batch. `kj.check()` runs them earlier.

### 5.2 Publication

Commit replays the recorded commands through `Session::commit` on the control thread with the original base. If the musician edited in the meantime, the result is `conflict` and nothing changes. KJ never reruns a script on a newer revision by itself: the caller decides.

## 6. Gaps in the host

| ID | Finding | Evidence | Required change |
| --- | --- | --- | --- |
| L1 | Most project queries exist only inside the desktop gateway and build JUCE values. The core and `kj-headless` answer only a few | `modules/ui/core/LiveSession.cpp` | Move the project reads to a JUCE-free query module that returns typed rows. The gateway, the CLI and scripts use it |
| L2 | Operation parsers read only text records. A record is limited to 1,024 bytes and a note list to 128 notes, while the command itself accepts 8,192 | `note_list` in `modules/api/api.cpp`, `max_bulk_notes` | Let the same registry entry read from text or from typed values |
| L3 | The registry does not say which created ID is the main result. `sources.duplicate` returns the new notes in `created` and the new source in `createdSources` | `clone_source` in `modules/commands/session.cpp` | Add `creates` to each operation, for example `clip`, and publish it in discovery |
| L4 | A batch holds at most 1,024 commands | `max_batch` | Make the limit a parameter of the caller. Wire batches keep their limit |
| L5 | A VST3 type is loaded on the control thread at first use | `load_offered` in `modules/ui/core/LiveSession.cpp` | A run asks the control thread and waits. The wait does not count as script time |

L1 to L4 are closed by [ADR-082](../decisions/0082-shared-typed-operations-and-queries.md). L1 to L3 help every client, not only scripts.

## 7. Script API

One global table, `kj`. Names come from discovery with `-` replaced by `_`: `audio-regions.set-fades` becomes `kj.audio_regions.set_fades`.

### 7.1 Operations

An operation takes one table with the field names of discovery. It returns the ID of the created entity (L3), then a receipt with all created IDs.

```lua
local bar = 4 * kj.ppq
local track = kj.tracks.add{ name = "Hats" }
local clip = kj.clips.add{ track = track, name = "Hats A", start = 0, length = 8 * bar }

local notes = {}
for step = 0, 8 * 16 - 1 do
  local accent = step % 4 == 0 and 24 or 0
  if step % 2 == 0 or math.random() < kj.args.density then
    notes[#notes + 1] = { step * bar // 16, 90, 42, 70 + accent + math.random(-6, 6) }
  end
end
kj.midi.add_notes{ clip = clip, notes = notes }

return { track = track, notes = #notes }
```

- Fields have the types, units and bounds of discovery. Missing, unknown and mistyped fields are errors. Nothing is guessed or clamped.
- Ticks and IDs are integers. A float with an exact integer value is accepted. `2.5` ticks is an error, so scripts round explicitly. An ID may also be the decimal text that clients receive, so `kj.args.clip` works as it is.
- A note is `{start, duration, pitch, velocity}`, or the same with field names. Rows returned by a query are accepted as they are.
- Device values are native Lua values. KJ converts them with the declared parameter type. The tagged form `"f:0.5"` also works.

### 7.2 Queries

`kj.query.<kind>{...}` uses the kinds and parameters of `kj_query`, without base, offset or limit, and returns the complete list. It reads the candidate, so a script sees its own changes.

```lua
-- Invert every used source into a new one and keep the original.
for _, source in ipairs(kj.query.sources()) do
  local notes = kj.query.source_notes{ source = source.id }
  if #notes > 0 then
    local low, high = 127, 0
    for _, n in ipairs(notes) do low, high = math.min(low, n.pitch), math.max(high, n.pitch) end
    for _, n in ipairs(notes) do n.pitch = low + high - n.pitch end
    local copy = kj.sources.duplicate{ source = source.id, name = source.name .. " inverted" }
    kj.sources.replace_notes{ source = copy, notes = notes }
  end
end
```

`selection` is the musician's selection when the run started. Live meters, transport and hosting state are not available. A device query that reads audio also needs `audio.analyze`, as today.

### 7.3 Helpers

| Name | Meaning |
| --- | --- |
| `kj.args` | The caller's arguments, read-only |
| `kj.ppq`, `kj.base`, `kj.seed` | Ticks per quarter, base revision, seed |
| `kj.tick(bar, beat, tick)`, `kj.position(tick)` | Conversion through the candidate's meter map. Bars and beats start at 1 |
| `kj.random(seed)` | An independent random stream, so one part can change without moving the others |
| `kj.check()` | Validate the candidate now |
| `kj.progress(fraction, text)` | Shown in the status and in the KJ footer |
| `print(...)` | Captured in the result |

The return value becomes the JSON result. Tables must be plain lists or string-keyed records.

There is no built-in chord, scale or rhythm library in version 1. Scripts define what they need in a few lines, and the design stays theirs. A project can keep its own modules (section 12.2).

### 7.4 Errors

An error is a table with `code`, `message`, `operation`, `field`, `expected`, `received` and `line`. It prints as one readable sentence. An uncaught error ends the run, changes nothing and returns the script line. Syntax errors return line and message before anything runs.

### 7.5 Standard library

| Kept | Removed |
| --- | --- |
| Base functions, `math`, `string`, `table`, `utf8`, `coroutine` | `io`, `os`, `package`, `debug`, `load`, `loadfile`, `dofile`, `collectgarbage`, `string.dump`, the `%p` format |

`require` loads only saved scripts of the project (section 12.2). Source must be text. Precompiled Lua is always refused, because the interpreter does not verify it. `tostring` on a table or function gives a stable label instead of a memory address.

## 8. Limits and isolation

| Resource | Default | Maximum |
| --- | --- | --- |
| Source | — | 64 KiB of UTF-8 |
| Arguments, printed text, result | — | 64 KiB each. Longer printed text is cut and marked |
| Script time, without host waits | 10 s | 60 s |
| Total time, without listening | 30 s | 120 s |
| Listening | 5 minutes in total | 5 minutes, 16 renders, 96 MiB of kept audio |
| Lua memory | 256 MiB | 256 MiB. The process limit is 384 MiB |
| Commands | — | 20,000 |
| Created entities | — | 50,000, and never above the project limit of 100,000 |
| Notes per operation | — | 8,192 |
| Caught operation errors | — | 1,000 |
| Runs | — | 1 active per open project (section 8.1), 4 finished runs kept for 10 minutes |

Three layers enforce them:

1. **Inside Lua.** A counting allocator, and an instruction hook every 10,000 instructions. When time is up, the hook also lowers its own interval to 1. Without that step a loop around `pcall` swallowed the error forever. With it the script stopped at its 500 ms limit.
2. **From KJ.** A watchdog kills the process 250 ms after the deadline. This is the only layer that stops a long pattern match, which never reaches the hook.
3. **From the system.** On Windows: an [AppContainer](https://learn.microsoft.com/windows/win32/secauthz/appcontainer-isolation) without capabilities, a kill-on-close job with one process and a memory limit, no inherited handles except the two pipes, and mitigation policies that forbid child processes, foreign libraries and dynamic code. Each run has a container of its own, removed at its end. Lua has no JIT, so it needs neither. If this setup fails, the run is refused. There is no fallback without isolation.

On Linux, `kj-headless` uses resource limits and a system call filter that allows only reading, writing, memory and exit. macOS gets its own profile with the macOS port. Until then scripts are unavailable there.

A crash, kill or protocol error ends one run with `script_failed`. The project, history and playback are unaffected.

### 8.1 One script at a time

Only one run is active in an open project, whichever client started it and in every mode, including `read` and `check`.

- **A second `script.run` is refused at once** with `busy`. The error gives the step name and elapsed time of the active run, but not its source, result or `runId` when it belongs to another client. Nothing is started or queued.
- **There is no queue.** Two runs from the same base could not both commit: the first commit changes the revision and the second gets `conflict`. A queued script would also start on music its author has not read.
- **Ordinary edits stay possible** during a run, from the musician and from other clients. If one lands first, the commit of the run gets `conflict` and changes nothing.
- **Finished previews do not block.** Several can wait for a decision, but after one is committed the others on the old base get `conflict` and must run again.
- **Only its own client or the musician can stop a run.** The time limits guarantee that a forgotten one ends within two minutes, or seven when it listens.
- Inside a script, coroutines take turns on one thread. There is no parallel execution.

Separate KJ windows with different projects are independent. `kj-headless script` refuses an existing output file unless `--overwrite` is passed, and never touches an open session.

Parallel runs would only help read-only or long listening scripts. S6 keeps one run. Reconsider if measured waits justify it.

## 9. Reproducibility

The same source, arguments, seed and base give the same commands on the same KJ build. The host passes a fixed hash seed and seeds `math.random` with `kj.seed`, which the caller can set. Otherwise KJ picks one and reports it.

Three limits are documented for authors. `pairs` order is stable but arbitrary. Tables used as keys are ordered by address and change between runs, so iterate over lists instead. `math.sin`, `math.exp` and similar functions can differ in the last digit between operating systems.

There is no clock. A script that needs a date receives it as an argument.

## 10. Live session and MCP

`script.*` methods join the live table with `scriptVersion: 1`, so an older worker or desktop simply does not offer the tool.

| Method | Scope | Effect |
| --- | --- | --- |
| `script.run` | `project.read`; `project.write` for `preview` and `commit` | Starts a run at a base revision and returns `runId` |
| `script.status` | same grant | State, progress and, when finished, the full report |
| `script.commit` | `project.write` | Publishes a finished preview exactly as it ran |
| `script.cancel`, `script.release` | same grant | Stop a run, or drop a finished one |

The source does not fit the one-line records of `KJ-EDIT`. The body is `KJ-SCRIPT 1`, then a byte count and the raw text for source and arguments. The request limit grows from 70 to 136 KiB for this method only.

### 10.1 The tool

`kj_run_script` takes:

| Field | Meaning |
| --- | --- |
| `session`, `base` | As in the transaction tools |
| `source`, `args`, `seed` | The program and its input |
| `mode` | `check` compiles only. `read` allows queries and rejects operations. `preview` is the default. `commit` publishes when the run succeeds |
| `step` | Name of the undo step. Default: "Script" |
| `save`, `saved` | Keep the program in the project under a name, or run a kept one instead of `source`. Without `save` nothing is kept |
| `run_id`, `action` | `status`, `commit`, `cancel` or `release` for an earlier run |

The worker waits up to 10 seconds and returns the report, or `running` with the `runId`. The report has `state`, `revision` or `candidateRevision`, `seed`, `result`, `printed`, `commands` counted by operation, created IDs, elapsed time and the error if any. Created notes are only counted, because listing thousands of IDs would bring the original problem back. The script returns the IDs it cares about.

`kj_render_audio` accepts `run_id` as its candidate. An agent can preview, render, measure and then commit exactly what it measured.

A lost reply follows the existing rule for uncertain writes: read the status first, never resend automatically.

### 10.2 Teaching the agent

- The tool description contains a ten-line example and the naming rule.
- `kj_discover_operations` for one operation also returns its Lua call.
- The [skill](../../services/mcp-worker/skills/kj-daw/SKILL.md) says when to use it: more than about 20 notes, any loop, or any edit computed from existing material. It also says never to start a second `kj-mcp`.

### 10.3 What the musician sees

- No additional approval. The existing dialog states that **Read and Edit** includes running scripts.
- While a run is active, the footer shows its step name, progress and **Stop**. Editing and playback continue.
- One undo step with the given name, for example "Undo Hats variation".
- Revoking the grant, closing the project or disabling access cancels the run.

Scripting stays invisible in ordinary work, as the Project Vision asks.

## 11. Headless

```text
kj-headless script PROJECT SCRIPT.lua OUTPUT [--args JSON] [--seed N] [--report] [--overwrite]
kj-headless script PROJECT SCRIPT.lua --preview [--args JSON] [--seed N]
kj-headless discover-script
```

The first form writes a project, like `apply`; an existing output is refused with `conflict` unless `--overwrite` is passed. `discover-script` prints type annotations for editors, generated from the registry. Linux CI can therefore test the whole path except the live session and the Windows sandbox.

## 12. Listening and reuse

[ADR-132](../decisions/0132-scripts-that-listen-and-stay.md) records both.

### 12.1 Listening inside a script (S6)

An algorithm can search for a result by measurement, for example adjust levels until a loudness target is met. All three functions hear the candidate as it is at that moment. They take a range (`start` and `["end"]`, or `section`) and `tracks`, with the meaning of `kj_render_audio`.

| Name | Meaning |
| --- | --- |
| `kj.render{...}` | Renders and keeps the audio in KJ. Returns its number and its range, length and rate |
| `kj.analyze{...}` | Measures a kept `render`, or the candidate directly. `compare` names a second render of the same length. `analyzers`, `bars` and `events` are those of the analysis tools |
| `kj.analyze_tracks{...}` | One row for each track, group and the mix. `bars` is the number of bars in a section, `mix_only` leaves the tracks out |

They need the scopes `audio.render` and `audio.analyze` and work in every mode that runs. Their time and number are limited apart from the program (section 8). The audio itself never enters Lua.

### 12.2 Saved scripts and modules (S7)

A run keeps nothing by default. With `save` and a name, the project keeps source, arguments, seed and runtime version, linked to the material that the run made. That is meant for generators and randomizers that will be used again. `saved` runs one by name, with its own arguments and seed unless others are given.

`require("Name")` runs another saved script once and returns its value, so scripts can share functions. Generated notes stay ordinary notes and open without the runtime. No script starts by itself. The owner decides whether a script list appears in the desktop.

## 13. Design measurements

Throwaway prototype of December 23, 2026: Lua linked directly to the release build of the KJ core on one shared cloud Xeon at a nominal 2.3 GHz, GCC 13 at `-O2`. It guides the choices above. It is **not** evidence for Windows, for the process boundary combined with the binding, or for the finished feature.

| Measurement | Result |
| --- | --- |
| New song: 21 tracks, 128 bars, 10,768 notes, 63 operations | 21–23 ms in total, of which 16–17 ms are project copies that `Candidate` removes |
| Same script on top of the Glass Amen project (3,679 notes) | 35–41 ms |
| Invert all 3,679 notes of Glass Amen into new sources | 7–10 ms |
| Commit the recorded song as one batch | 0.7–1.8 ms, equal to the candidate |
| 1,002 single operations on Glass Amen | 251 ms with a project copy per call, 0.2 ms as one batch |
| Lua memory for the song, peak | 0.2 MiB, notes of one track at a time |
| Start of a process with a ready Lua state, run and exit | 1.6 ms median, Linux |
| Round trip between two processes, 64 B to 64 KiB | 21–27 µs median, 49–70 µs at the 99th percentile, Linux sockets |

At that rate, process calls would add about 2 ms to the song and about 25 ms to 1,000 single operations.

| Hostile script, 500 ms limit | Lua 5.4 and 5.5 | Luau |
| --- | --- | --- |
| Endless loop | Stopped at 500 ms | Stopped at 500 ms |
| Endless loop inside `pcall` | **Never stopped**; stopped at 500 ms in 5.5 with the fix of section 8 | Stopped at 500 ms |
| Pattern with heavy backtracking | **Never stopped**, needs the kill | Stopped at 500 ms |
| Unlimited allocation | Within 256 MiB, then time limit | Memory error at 256 MiB |
| Endless recursion, invalid sort function | Clean error | Clean error |

## 14. Acceptance

**Correctness**

- For every registry operation, a generated test calls the Lua binding and the text batch on equal projects and compares the results. The same for every project query.
- Preview, `script.commit` and `commit` mode give identical projects and IDs. A failed or cancelled run leaves revision, history, dirty flag and allocators unchanged.
- One undo removes the whole run, one redo restores it, and save and reopen keep it.
- A caught error leaves no partial change, checked after a failure at each point of a multi-step operation.
- Two processes give identical command lists for the same input, including `pairs` over string keys.

**Safety**

- Every row of the hostile table ends within the deadline plus 500 ms, and memory stays under the limit.
- From inside the sandbox, with native test code instead of Lua: no user file, network, registry key of the user, child process, other helper or other KJ handle is reachable. On Windows the folder of its own container is, until the run ends.
- Frame codec fuzzing under ASan. Killing `kj-script` at random points during playback causes no underrun and no project change.
- Two clients that start scripts at the same moment: exactly one runs, the other gets `busy`. An edit during a run makes its commit fail with `conflict`. Neither case changes the project.
- Denied without `project.write`, after revocation, on a stale base and in the wrong session.

**Use**

- The song of section 13 finishes in under one second on the owner's computer, from tool call to commit.
- A fresh agent with only `kj-mcp` and the skill completes four tasks: compose a multi-track section, transform existing material, humanize a selection, and fix a script from its error message. It uses **one approval, no external script and no second worker**. Run it with at least two different clients.
- The owner listens to the composed section and checks Stop and Undo.

## 15. Work packages

| Package | Content | Needs | Done when |
| --- | --- | --- | --- |
| **S1** Runtime | Pinned Lua with patches and notices, the `script-host` application, library allowlist, limits, frame codec, decision record | Owner go-ahead | Hostile table and reproducibility pass on Linux and Windows, without the system sandbox |
| **S2** Core | `Candidate`, typed operation input, `creates`, query module (L1 to L4) | #123 merged, because it changes the same files | Existing tests pass, the gateway uses the query module, generated state shows `creates` |
| **S3** Binding and CLI | The `scripting` module, `kj` table, errors, helpers, `kj-headless script`, Linux isolation, type annotations | S1, S2 | Correctness list passes on Linux |
| **S4** Desktop | `script.*` methods, worker thread, watchdog, Windows sandbox, footer with Stop, L5, dialog text, decision record | S3 | Safety list passes on Windows |
| **S5** MCP | `kj_run_script`, `run_id` in renders, discovery examples, skill | S4 | Use list passes |
| **S6** Listening | Section 12 | S5 | A script reaches a loudness target on a fixture |
| **S7** Reuse | Section 12, without packages (SDK-001) | S5 and an owner decision | A script saved on request runs again after reopening, and modules load |

S1 to S5 are the first release. The bridge problem of section 1 is solved only when S5 is done. The Windows sandbox of S4 is the riskiest part. It was reviewed independently on December 25, 2026 ([ADR-084](../decisions/0084-scripts-in-the-open-project.md)).

## 16. Open questions

1. Does the AppContainer work from every folder in which a musician unpacks KJ, or must KJ grant read access to `kj-script` first? S1 tests this early.
2. How long does the process take to start on Windows with antivirus active? The first measurement, on a CI machine, is 10 ms for start, answer and exit. If a musician's computer exceeds 200 ms, keep one process ready.
3. Are 20,000 commands and 50,000 created entities enough for real sessions? S5 measures them on agent tasks.
