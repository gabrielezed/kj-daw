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

**Built-in instruments.** The Wave Synth layers three oscillators, with waves you can draw and a modulation matrix. Drum builds one sound per track from a tone, noise, metal and your own sample, and starts from 64 factory sounds or a whole kit.

<table>
  <tr>
    <td width="50%"><img src="docs/images/wave-synth.png" alt="Wave Synth panel with waveform screens, filter, envelopes, LFOs and modulation matrix"></td>
    <td width="50%"><img src="docs/images/drum.png" alt="Drum panel with a picture of the hit and its tone, noise, metal and sample sections"></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/engineering/native-wave-synth.md">Wave Synth</a></td>
    <td align="center"><a href="docs/engineering/native-drum.md">Drum</a></td>
  </tr>
</table>

**Built-in effects.** Each main mixing effect has a panel that draws what it does while the music plays. The EQ has sixteen bands, which can also move with the level of the sound or of another track.

![EQ panel with five bands over the spectrum before and after the effect](docs/images/equalizer.png)

<table>
  <tr>
    <td width="50%"><img src="docs/images/compressor.png" alt="Compressor panel with level history, gain reduction and curve"></td>
    <td width="50%"><img src="docs/images/multiband.png" alt="Multiband Dynamics panel with three bands over the spectrum"></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/engineering/native-compressor.md">Compressor</a>, five styles</td>
    <td align="center"><a href="docs/engineering/native-multiband.md">Multiband Dynamics</a>, up to six bands</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/distortion.png" alt="Distortion panel with its curve and the shaped wave"></td>
    <td width="50%"><img src="docs/images/envelope.png" alt="Envelope panel with a drawn shape and the last five seconds"></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/engineering/native-distortion.md">Distortion</a>, seven styles</td>
    <td align="center"><a href="docs/engineering/native-envelope.md">Envelope</a>, started by notes, level, hits or tempo</td>
  </tr>
  <tr>
    <td align="center" colspan="2"><img width="50%" src="docs/images/ir-loader.png" alt="IR Loader panel with two impulse responses and their frequency response"></td>
  </tr>
  <tr>
    <td align="center" colspan="2"><a href="docs/engineering/native-convolver.md">IR Loader</a>, cabinets and rooms without latency</td>
  </tr>
</table>

**Working with samples.** The Sampler slices and loops audio. KJ finds the notes, likely keys and tempo of a recording, and **FITS HERE?** says where it clashes with the tracks under it and which transpositions may sit better. It is advice: you listen and decide.

<table>
  <tr>
    <td width="50%"><img src="docs/images/sampler.png" alt="Sampler editor with a drum break waveform and its sample, pitch and playback knobs"></td>
    <td width="50%"><img src="docs/images/sample-fit.png" alt="Item Properties with the tempo, analysis and fit panels of an audio item"></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/engineering/native-sampler.md">Sampler</a></td>
    <td align="center"><a href="docs/engineering/sample-fit.md">Sample fit</a></td>
  </tr>
</table>

## Recently added

- **Lua scripts.** One program can write or rework a whole arrangement, from the command line or through an agent in the open project. It runs in a sandbox and lands as one undo step ([guide](docs/engineering/scripting.md)).
- **Render to Audio and separate tracks.** Turn a track, group or the master into audio inside the project, or export every track to its own file.
- **Sample library.** Add the folders where you keep your sounds. KJ finds out which are loops or single hits, and their note, key and tempo. Agents find them by name or tag and copy them into the project.
- **Presets.** Save the sound of any instrument or effect, VST3 included, and recall it in every project. A preset of a Drum, a Sampler or an IR Loader keeps its sample. Import and export `.vstpreset` files.
- **Several sends per track.** Feed up to eight groups at once, before or after the fader.
- **Recovery copies.** KJ keeps unsaved work aside and offers it again after a crash.
- **Pattern loops at the right tempo.** A looped pattern plays at the tempo of the place where the song uses it.

The [changelog](CHANGELOG.md) has the rest.

## A session with an agent

1. In KJ, choose **Session → Enable Local Access**. The agent's MCP client calls `kj_connect`, and you approve the request in **Session → Review Connection Request**.
2. You ask: "Make the bass in the chorus walk up to the root instead of repeating it." The agent reads the clips with `kj_query` and finds the operations it needs with `kj_discover_operations`.
3. It calls `kj_preview_transaction` and shows you what will change. It can render the candidate with `kj_render_audio` and check it with `kj_analyze_audio`.
4. On your go-ahead it calls `kj_commit_transaction`. If you don't like it, press Ctrl+Z in KJ.

Setup for Codex and other MCP clients is in the [MCP guide](docs/engineering/mcp.md). An agent skill that teaches the workflow is in `services/mcp-worker/skills/kj-daw/`.

## What works today

This list describes what is implemented, not what is finished.

Arrangement with nested tracks, MIDI clips, reusable patterns and a Channel Rack; Piano Roll with a typing keyboard; audio import, regions, takes and fades; tempo and meter maps; a mixer with groups, sends, sidechain, inserts and automation; built-in Poly Synth, Wave Synth, Drum and Sampler; native mixing effects; VST3 instruments and effects on Windows; recoverable saves with autosave; WAV export of the mix or of separate tracks; sandboxed Lua scripts. See [current state](docs/agents/current-state.md) for the boundaries.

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

## Headless audio generation

CI builds and uploads the artifacts `kj-headless-windows-x64` and `kj-headless-linux-x64`, each containing `kj-headless-<version>-<platform>.zip` or `.tar.gz` with `kj-headless`, `kj-script`, version, checksums, license notices, the agent skill and a guide. They generate sound effects, interface sounds, loops and layered tracks without a window, display or audio device. Build a package locally with `tools/package-headless.ps1` and verify it with `tools/test-headless-package.ps1`; see the [headless audio guide](docs/engineering/headless-audio.md) and the [`kj-headless` skill](skills/kj-headless/SKILL.md).

## Contributing

The code is written by coding agents directed by the owner. Agents start from [AGENTS.md](AGENTS.md). Direction is in the [Project Vision](PROJECT_VISION.md) and the [roadmap](docs/roadmap/README.md).

## Thanks

KJ stands on the work of other people. Thank you to everyone who wrote, documented and maintains these projects.

**[JUCE](https://juce.com), by Raw Material Software, comes first.** The whole desktop is built on it: windows and drawing, audio devices, audio files and plug-in hosting. JUCE in turn brings these into KJ:

- [VST3 SDK](https://github.com/steinbergmedia/vst3sdk) and the ASIO SDK, by Steinberg, for plug-ins and low-latency audio on Windows.
- [HarfBuzz](https://harfbuzz.github.io) and [SheenBidi](https://github.com/Tehreer/SheenBidi), which shape every line of text.
- [FLAC](https://xiph.org/flac/) and [Ogg Vorbis](https://xiph.org/vorbis/), by Xiph.Org, for audio files.
- [libpng](http://www.libpng.org/pub/png/libpng.html), the [Independent JPEG Group](https://ijg.org)'s library and [zlib](https://zlib.net), for images and compression.

**In the engine**

- [Signalsmith Stretch](https://github.com/Signalsmith-Audio/signalsmith-stretch), by Geraint Luff, changes the pitch and length of audio items independently.
- [Signalsmith Linear](https://github.com/Signalsmith-Audio/linear), by the same author, is the small library with the FFT that Stretch runs on.
- [Lua](https://www.lua.org), from PUC-Rio, runs the scripts.

**In the MCP worker**

- [Go](https://go.dev) and its `oauth2`, `sync`, `sys` and `time` modules.
- The [MCP Go SDK](https://github.com/modelcontextprotocol/go-sdk), with [jsonschema-go](https://github.com/google/jsonschema-go).
- [asm](https://github.com/segmentio/asm) and [encoding](https://github.com/segmentio/encoding), by Segment, and [uritemplate](https://github.com/yosida95/uritemplate), by Kohei Yoshida.

**Behind the scenes**

- [Catch2](https://github.com/catchorg/Catch2) runs the C++ tests. The [MCP Python SDK](https://github.com/modelcontextprotocol/python-sdk), [pywin32](https://github.com/mhammond/pywin32) and the packages in [requirements.lock](tests/mcp/requirements.lock) test the agent connection.
- [CMake](https://cmake.org), [Ninja](https://ninja-build.org), [ccache](https://ccache.dev), [GCC](https://gcc.gnu.org), [clang-tidy](https://clang.llvm.org/extra/clang-tidy/), [Python](https://www.python.org) and [PowerShell](https://github.com/PowerShell/PowerShell) build and check KJ.
- On Linux, desktop development builds also use [ALSA](https://www.alsa-project.org), [FreeType](https://freetype.org), [Fontconfig](https://www.freedesktop.org/wiki/Software/fontconfig/), [X.Org](https://www.x.org) and, when present, [JACK](https://jackaudio.org).

**Published research**

KJ's own code also follows methods that their authors chose to share:

- Filters and dynamics: Andrew Simper, Martin Vicanek, Julius O. Smith, and Giannoulis, Massberg and Reiss.
- Drum: Werner, Abel and Smith, on the TR-808 cymbal.
- Pitch, key and fit: de Cheveigné and Kawahara, Temperley, Plomp and Levelt, Hutchinson and Knopoff, and Parncutt.
- Tempo: Böck and Widmer, Percival and Tzanetakis, Font and Serra, Grosche and Müller, and Ellis.

Versions and license terms are in the [third-party notices](THIRD_PARTY_NOTICES.md).

## License

[GNU Affero General Public License, version 3 only](LICENSE) (AGPL-3.0-only). [Third-party notices](THIRD_PARTY_NOTICES.md).
