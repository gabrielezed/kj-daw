# Implementation plan

Each increment ends with a repeatable musical test. Codex integration runs through the first milestone. The first graphical window follows once there are notes to edit and two versions to audition.

## M1 · Codex edits an open session and returns an auditionable beat

1. Prepare a two-bar reference session at 120 BPM in 4/4 with kick, snare, and hi-hat, explicit drum mapping, and redistributable synthesized sounds. Create a headless CMake target and a CTest test that reopens the fixture and preserves IDs, positions, and velocities.
2. Start the control service with the fixture. Implement selection reads, note queries, variants, velocity edits, and undo. A batch referencing a nonexistent note must fail atomically. A second client with a stale revision must receive a conflict.
3. Expose context and discovery through the stdio bridge. Verify early with the real Codex client that it can read the drum mapping in the open session. On Windows, use a named pipe scoped to the current user. Require explicit session association. Test two sessions and revocation.
4. Connect the Lua worker to MIDI primitives. Preview a change and apply it to a variant. Cancel a looping script and replay an already applied request. Both operations must preserve the revision count.
5. Render the original and variant to stereo WAV at 48 kHz with the built-in instrument. The exact fixture interval, with the tail excluded, yields 192,000 frames per channel in both versions. Verify identical protected drum events and different output samples in the edited hi-hat windows.
6. Run the full test from Codex. Use the prompt “Make the offbeat hi-hats quieter in the second bar. Keep the kick, snare, and timing intact. Let me hear the variant.” Capture the diff, previews, and source revision. Close Codex, reopen the project, and verify that the variant remains editable.

Once the bridge is on the PATH, register it with `codex mcp add kj -- kj-mcp`. The syntax was checked against local CLI help. KJ's session service must already be running when Codex launches the proposed `kj-mcp` executable. Use a deterministic client for automated protocol tests and the real Codex client to verify discovery and completion from the musical prompt alone.

## Subsequent increments

| Milestone | Work in dependency order | Exit criterion |
| --- | --- | --- |
| M2 · Play and edit | Playback device, transport, looping, WAV import, note and clip editing, and an initial raylib view for transport, grid, undo, and A/B. | With Codex closed, create a beat, loop it, edit a note, and save. Open a Codex variant in the same grid. |
| M3 · Record and mix | Audio and MIDI capture, arrangement, mixer, automation, buses, stems, peak/RMS, and offline analysis. | Record a take, measure two stems, ask for a level adjustment, and compare measurements over the same interval. |
| M4 · Host plugins | VST3 instruments and effects, parameters, presets, state, latency, and reopening with missing plugins. Follow with CLAP and AU on macOS. | Restore a session with an instrument and insert, resolve an automated parameter by ID, and verify alignment of direct and processed paths with an impulse. |
| M5 · Combine ideas | Persistent revision graph, field-level diffs, three-way merge, dependencies, crash recovery, and reusable scripts. | Import only the accents from a variant and present a divergent manual edit as a choice. Interrupt a save and reopen an intact revision. |
| M6 · Scale the audio engine | Serial and parallel baselines, scheduling for independent branches, live path, anticipatory processing, freeze, profiling, and isolated plugin recovery. | On the same hardware and project, document output samples, missed deadlines, and maximum stable load for independent tracks, a serial chain, and a sidechain graph. |
| M7 · Complete the workflow | Complete piano roll and arrangement, browser, audio editing, modulation, accessibility, distribution, and documented SDK. | A producer takes a song from recording to export in the GUI. A second MCP client makes a variation using the same API. |

From M1, measure offline block duration and query cost with versioned fixtures. Begin real-time measurements in M2 and add plugin cases in M4 to guide M6. A first-party harness and potential subscription are independent future product work.
