<p align="center">
  <img src="apps/desktop/assets/kj-icon.svg" alt="KJ logo" width="144">
</p>

<h1 align="center">KJ</h1>

<p align="center"><strong>A native DAW for making music with an AI agent beside you.</strong></p>

> [!WARNING]
> **KJ is a heavy work in progress.** It is pre-release software that changes every day. Expect bugs, missing features and breaking changes. There is no installer or stable release yet, audio recording is not implemented, and many features still await acceptance testing. Keep backups of any project you care about.

![KJ arrangement view with thirteen tracks of audio regions and MIDI clips](docs/images/arrangement.png)

KJ is not a generator that makes the music for you. The musician composes, arranges and mixes in a normal desktop workspace. An agent connected over MCP works on the same open session through the same operations the GUI uses.

The desktop runs on Windows x64. The core and the command-line tool also build on Linux.

## What makes it different

- **Same operations for GUI and agent.** Every musical edit the desktop can make is a public operation, and every state it changes can be read back in full. This is enforced as an architectural invariant, not a wish list.
- **Preview before commit.** An agent proposes a batch of edits, the musician previews it, and the commit is atomic. A commit against a project that changed in the meantime is rejected instead of overwriting the musician's work.
- **Shared undo.** Agent commits land in the same history as the musician's own edits, so Ctrl+Z undoes them in the desktop.
- **Explicit permission.** The musician enables access, sees each connection request and grants read-only or read-and-edit scope. Transport control is a separate scope.
- **The agent can listen.** It can render a committed revision or an uncommitted candidate and analyze the audio, so it measures the result instead of guessing.
- **Checkpoints and variants.** Musical versions live next to the project and are reachable from the agent as well as the desktop.

## A look inside

**Mixing.** The Sound Engineer layout docks the mixer under the arrangement, with channel strips, group buses, inserts, pan and automation.

![Sound Engineer layout with the audio asset list, the arrangement and the docked mixer](docs/images/mixer.png)

**Writing.** The Piano Roll opens under the arrangement, with a lane for velocity, pitch bend and MIDI controls.

![Piano Roll showing a four-bar chord progression and its velocity lane](docs/images/piano-roll.png)

**Built-in instruments.** The Sampler slices and loops audio. The Wave Synth layers three oscillators.

<table>
  <tr>
    <td width="50%"><img src="docs/images/sampler.png" alt="Sampler editor with a drum break waveform and its sample, pitch and playback knobs"></td>
    <td width="50%"><img src="docs/images/wave-synth.png" alt="Wave Synth editor with the knob panels of its three oscillators"></td>
  </tr>
  <tr>
    <td align="center">Sampler</td>
    <td align="center">Wave Synth</td>
  </tr>
</table>

## A session with an agent

1. In KJ, choose **Session → Enable Local Access**. The agent's MCP client calls `kj_connect`, and you approve the request in **Session → Review Connection Request**.
2. You ask: "Make the bass in the chorus walk up to the root instead of repeating it." The agent reads the clips with `kj_query` and finds the operations it needs with `kj_discover_operations`.
3. It calls `kj_preview_transaction` and shows you what will change. It can render the candidate with `kj_render_audio` and check it with `kj_analyze_audio`.
4. On your go-ahead it calls `kj_commit_transaction`. If you don't like it, press Ctrl+Z in KJ.

Setup for Codex and other MCP clients is in the [MCP guide](docs/engineering/mcp.md). An agent skill that teaches the workflow is in `services/mcp-worker/skills/kj-daw/`.

## What works today

This list describes what is implemented, not what is finished.

Arrangement with nested tracks, MIDI clips, reusable patterns and a Channel Rack; Piano Roll with a typing keyboard; audio import, regions, takes and fades; tempo and meter maps; a mixer with groups, sends, inserts and automation; built-in Poly Synth, Wave Synth and Sampler; VST3 instruments and effects on Windows; recoverable saves and long stereo WAV export. See [current state](docs/agents/current-state.md) for the boundaries.

## Build

Windows x64, from an MSVC developer shell with CMake and Ninja on PATH:

```powershell
cmake --preset desktop-release
cmake --build --preset desktop-release
& .local/build/desktop-msvc/kj-desktop_artefacts/Release/KJ.exe
```

Linux, core and `kj-headless` only:

```sh
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
.local/build/debug/bin/kj-headless render tests/fixtures/copper-coast.kj copper-coast.wav --stereo
```

## Contributing

The code is written by coding agents directed by the owner. Agents start from [AGENTS.md](AGENTS.md). Direction is in the [Project Vision](PROJECT_VISION.md) and the [roadmap](docs/roadmap/README.md).

## License

[GNU Affero General Public License, version 3 only](LICENSE) (AGPL-3.0-only). [Third-party notices](THIRD_PARTY_NOTICES.md).
