# Changelog

## Unreleased

- #239: drag an effect to another place in its chain, and click it once to open it. The FX chain and the native effects are now panels inside KJ that you can move, with an X, instead of Windows windows. You can use the mixer, the arrangement and the transport while they are open. Right-click an effect to bypass or remove it without opening it. **Up**, **Down** and **Edit** are gone; Alt+Up and Alt+Down move the selected effect. Tooltips now show in the main window.
- #240: the panel of a track instrument has an X.
- #238: the original editor of a VST3 plug-in returns above KJ after Alt+Tab, and **Editor open** always brings it to the front.
- #242: the mixer shows a strip for every group, with its own fader, meter and effects, beside the tracks. Before, only one group was visible at a time. A group that an agent adds appears at once. Click the output or a send of a strip to go to the strip of that group.
- #188: agents can send several requests at once. `kj-mcp` runs them one after the other instead of answering `busy`, and `kj_disconnect` goes before the ones that wait ([ADR-095](docs/decisions/0095-calls-take-turns.md)).
- #227: errors that say what to do. A limit names itself, the value and the maximum. An import of several files lists every file that cannot be used, and says for example "6 channels, at most 2". A full job queue and a second export say what is running and when to try again. An unknown field is answered with the name that the operation uses.
- #233: agents can record in the project what each track holds, such as a take, a microphone or a direct input, and how two tracks relate: alternative takes, doubles, the same source or bleed. A relation can be proposed, confirmed or rejected, and a rejected one is not proposed again. One read returns everything connected to a track. In **Track > Roles and Relations** you confirm or reject what an agent proposed and add your own. On request KJ measures how much later one of two microphones hears the same sound and whether its polarity is opposite. Projects are saved in format 28 ([ADR-093](docs/decisions/0093-roles-and-relations.md)).
- #231: invert the polarity of a track with the **Ø** lamp at the top of its mixer strip, for example when two microphones cancel each other. It acts before the effects and the sends, and on a parent it turns over all its children. Agents use `tracks.set-polarity`. Projects are saved in format 27 ([ADR-092](docs/decisions/0092-track-polarity.md)).
- #232: a parent track controls its children. The sound of a new subtrack passes through the effects, fader, pan and mute of the track that holds it, on up to eight levels. Soloing a parent lets its children be heard, and soloing a child keeps its parents open. In the mixer a track can go to its parent, to a group or straight to the master. Projects made earlier sound the same, because their subtracks keep the output they had. Projects are saved in format 26 ([ADR-091](docs/decisions/0091-a-parent-track-carries-its-children.md)).
- #230: large multitrack sessions. Exports no longer stop at 256 MiB of audio, so the mix and the separate tracks of a recorded band can be written. Each recording is held once in memory, and recordings may take half of the memory of the computer, at least 2 GiB. Projects open faster, and can hold 512 effects instead of 128. When a session does not fit, the message says how much memory it needs and how much is available ([ADR-090](docs/decisions/0090-one-copy-of-each-recording.md)).
- #216: agents can tell when an old `kj-mcp` is in use. `kj_session_status` names the builds of both programs and warns when they differ, a tool that this `kj-mcp` cannot use is no longer listed, and the guide says how to remove an old entry ([MCP guide](docs/engineering/mcp.md)).
- #218: imported MP3 files start where the original did. KJ removes the silence that the encoder added when the file states it, and says when it does not. MP3 files at 24 kHz and below now import too. Audio already in your projects does not move.
- #219: the first file that an agent saves or exports from a project that was never saved goes into a new folder for that project, never into another project's. KJ asks where once, even with Allow All in This Session, and **Settings > Saving** sets the folder that holds new projects ([ADR-094](docs/decisions/0094-a-folder-for-each-new-project.md)).
- #217: PCM and 32-bit float WAV files with extra bytes in their format chunk now import.
- #209: a new **Envelope** effect shapes the volume and a filter of any track. Start it with the notes of a track, which can be muted, with the level or the hits of the sidechain, or with the tempo. Drag an ADSR or draw a line of up to 64 points. A panel shows what started it. Projects open unchanged and are saved in format 25 ([guide](docs/engineering/native-envelope.md), [ADR-089](docs/decisions/0089-notes-for-effects.md)).
- #210: new **Drum** instrument, one drum or percussion sound per track. It layers a tone, noise, metal and your own sample, with drive, filters and small variations from hit to hit. 64 factory sounds go from classic machines to house, techno, hardcore, breakcore and industrial. In the Channel Rack, **+ Lane → New Drum Sound** adds one as a track, and **New Drum Kit** adds the sounds you choose from a family in a group of their own. Agents load the same sounds with `load-sound` ([guide](docs/engineering/native-drum.md)).
- #189: **Loop Pattern** plays at the tempo and meter where the pattern is used: at the playhead when it is inside the pattern, otherwise at its first use in the song. The Channel Rack shows that tempo beside the button. Drag it to hear the loop slower or faster without changing the project. Agents can do the same with `milli_bpm`, and `kj_transport_status` reports the tempo in use ([ADR-087](docs/decisions/0087-pattern-loop-tempo.md)).
- #187: clearer errors for agents. A refused note is counted in the list that was sent, also when KJ received it in pieces. A meter change that leaves later points off a bar line names itself and the points, with the bar lines around them. Removing a group in use names the tracks that feed it. When `kj-mcp` and KJ do not fit, the message gives both versions and says to reopen the client. **Reset Defaults** and `devices.reset-parameters` now return a native instrument completely to its defaults, including custom Sampler cuts and the drawn waves of the Wave Synth; one Undo brings them back. `combine` lists the `take` keys that matched no conflict in `unusedTake`.
- #133: `kj-headless script` runs a Lua program on a project and writes the result to a new file. Scripts use every operation and query, run in a sandboxed process with time and memory limits, and report the line of an error. `discover-script` writes type annotations for editors ([guide](docs/engineering/scripting.md)). An authorized client can run one in the open project through the local session. The footer shows its name and progress with **Stop Script**, you keep working meanwhile, and the result is one Undo. Agents use the MCP tool `kj_run_script`, and can render and measure a preview before they commit exactly that ([ADR-084](docs/decisions/0084-scripts-in-the-open-project.md)).
- #133: agents see in discovery which entity each operation creates, and `kj-headless query PROJECT KIND` answers every project query that the live session has, such as `query Song.kj notes clip=12`. Changing an instrument parameter and removing the instrument in the same batch now works ([ADR-082](docs/decisions/0082-shared-typed-operations-and-queries.md)).
- Ctrl+S saves a project made with an earlier KJ in its own file instead of asking for a new name. The first time, KJ keeps the original beside it, for example `Song.kj.format-23.bak`. Agents can save these projects with `project.save` too ([ADR-086](docs/decisions/0086-saving-older-projects-in-place.md)).
- #196: KJ keeps a recovery copy of unsaved work two minutes after a change, also for a project that was never saved. After a crash the next start lists what can be recovered: open it, save it as a new file, delete it or decide later. Your project file changes only when you save. **Settings > Saving** sets the interval or turns it off, and **File > Recover Unsaved Work** opens the list. Also `kj-headless list-autosaves`, `recover-autosave` and `discard-autosave` ([ADR-081](docs/decisions/0081-autosave.md)).
- #111: import a `.vstpreset` file into your presets, or export a preset as one that other hosts read, from the **Presets** button. Agents can ask for the same through MCP, and you confirm each file ([ADR-080](docs/decisions/0080-preset-files.md)).
- #111: save the sound of any instrument or effect as a named preset and recall it in every project, from the new **Presets** button, MCP or the CLI. Applying one is a single undoable edit, and a preset survives a plug-in update ([ADR-079](docs/decisions/0079-device-presets.md)).
- #111: agents can read what a VST3 shows for its current values, such as "2.40 kHz" or "-6.0 dB", also when they come from a preset, and set a parameter by its text ("120 Hz") without opening the plug-in. Native devices answer the same reads ([ADR-078](docs/decisions/0078-readable-device-values.md)).
- #153: a track can feed up to eight groups at once, for example a reverb and a delay at different levels. Each send has a level knob, a switch and **PRE**, which takes the sound before the fader. The mixer strips show them all, and SENDS in the signal path adds, moves and removes them. Projects with one send open and sound as before ([ADR-076](docs/decisions/0076-several-sends-per-track.md)).

- #149: **File > Render** can write every track to its own file, before its effects, after them or both. All files start together and have the same length, in a new folder that appears only when the set is complete. Choose tracks and groups from a list. Also `render --tracks`, `export.tracks` and `kj_export_tracks` ([ADR-074](docs/decisions/0074-separate-track-files.md)).

- #152: **Render to Audio** turns a track, a group or the master into audio without leaving the project, for resampling. Choose everything, the time selection, a section or the selected clips, before or after the effects, with or without the tail. The audio lands on a new track in the same place, or only in the library, and the original can be muted. It renders in the background, can be cancelled, and one Undo takes everything back. Also as `kj-headless render-to-audio` and `kj_render_to_audio` ([ADR-075](docs/decisions/0075-render-to-audio.md)).

- #171: **Edit > Settings** (Ctrl+,) gathers audio, plug-in, appearance and editing preferences in one window, with a search and defaults for each section. Audio choices now wait for **Apply**, and a device that does not open brings the previous one back. "Default channels" is stereo again after a mono output. A damaged value in the settings file no longer changes the others.

- #151: Solo is now for listening. Soloing tracks no longer interrupts an agent, adds undo steps or marks the project as changed, and it is still there when you reopen the song. Exports ignore it unless you choose **SOLO ONLY** in the Render window (`render --solo`). Mute stays part of the song. After a real edit, a refused agent request lists what changed, so the agent no longer reads the whole project again ([ADR-073](docs/decisions/0073-solo-is-for-listening.md)).

- #128: **Track > Plug-ins > Plug-in Folders** opens the Plug-ins section of Settings, which lists every folder searched for VST3 plug-ins, with how many it holds. Added folders can be changed or removed, and no file on the disk is touched. A missing or oversized folder is named and no longer stops the others. The list survives a lost scan cache, and folders added before are kept ([reference](docs/engineering/vst3-instruments.md#plug-in-folders)).

- #124: the gain in Item Properties is heard while you drag it. Releasing it makes one undo step, and Escape goes back.

- #140: the window title and the project header show the file name once a project is saved, with the full path in a tooltip. **File > Open Recent** lists the last ten projects and names the ones that are missing. File dialogs start beside the open project, or in the folder used last for projects, exports or imports.

- #155: MCP clients see every KJ tool from the start, also those that read the tool list only once. Before approval, or without the needed scope, a tool explains what to do next and changes nothing ([ADR-071](docs/decisions/0071-tools-listed-before-approval.md)).

- #184: Windows notifications also announce Save As and export requests, and a request seen in front alerts if you leave KJ before answering. One icon stays in the notification area instead of a new one for each alert. The Session menu says whether Windows accepted, held back or refused the last alert.

- #186: a WAV export follows long reverbs and echoes until they fade, up to 60 seconds instead of ten. If an effect still sounds at that point, the Render window, `--report` and `kj_files_status` say so. Projects with shorter tails export the same file ([ADR-070](docs/decisions/0070-audible-effect-tails.md)).

- #183: **Detect Slices** in the Sampler finds the hits of a drum loop, also quiet ones under a louder sound, and cuts just before them. It has a Sensitivity, keeps the strongest hits when there are more than 63, and `count-attacks` tells how many it finds before anything changes. Slices already saved stay as they are.

- #185: discovery publishes the real limits of item pitch (cents, both ways) and of the sidechain `pre` switch and `source` (0 removes the key). A test compares every published range with what the operation accepts.

- #180: menus no longer show garbled characters instead of an ellipsis, and errors that quote accented names or paths read correctly. A test fails when a label or an error text skips the conversion.

- #179: when an agent connects, imports audio, saves a new file or exports, KJ now offers **Allow All in This Session** beside the plain choice. It stops the repeated questions for that client, and the 30-minute limit, until the project closes, the client disconnects or exits, or you choose **Revoke All Access**. Given on the connection, it also grants every permission ([ADR-069](docs/decisions/0069-allow-all-in-this-session.md)).

- MIX-007 (#175): Multiband Dynamics (`kj.multiband`), a new effect that controls loudness by frequency region. Up to six bands sit anywhere in the spectrum, and what lies outside them stays untouched. Each band can press down or lift what is loud, and lift or lower what is quiet, so it tames a booming bass, opens a drum loop or makes a mix denser. The bass stays clean at fast settings, and there is no latency unless you turn on look-ahead. Its panel shows the spectrum with the bands on it: click to add one, drag its edges and gain, and hear one band, its key or only the difference ([reference](docs/engineering/native-multiband.md)).
- MIX-008 (#192): a new Distortion replaces the old one. Seven styles (Clip, Tube, Overdrive, Fuzz, High Gain, Octave, Fold) go from warmth to metal at about the same loudness. Hardness and Bias shape the curve, Low Split keeps the bass clean, Focus chooses what gets distorted, and React lets the sound or another track raise or lower the drive. Mid or side only, parallel mix and 2x to 8x oversampling. Its panel draws the curve and the wave while the music plays. Older projects open with their values and may sound slightly different. Clients that set `curve` must use `style` and `hardness` ([reference](docs/engineering/native-distortion.md)).
- MIX-006 (#174): a new EQ replaces the old one. Sixteen bands with bells, shelves, cuts, notch and tilt that stay true up to 20 kHz, each on stereo, left, right, mid or side. A band can also move by itself while its region is loud, or while a key track plays. Linear phase with three resolutions. The panel shows the spectrum before and after, with another track over it if you like: double-click adds a band, drag moves it, the wheel changes Q. Agents get the same bands, the curve and live third-octave levels ([ADR-072](docs/decisions/0072-signals-of-running-effects.md)). Older projects open with their band and automation, and high frequencies may sound slightly different ([reference](docs/engineering/native-equalizer.md)).
- MIX-005 (#173): a new Limiter replaces the old one. It pushes the sound with Gain and holds a true-peak ceiling at every setting. Three styles (Transparent, Balanced, Loud), automatic release that leaves bass notes clean, look-ahead, link and 4x to 16x oversampling. Its panel shows what the ceiling cuts while the music plays, and you can hear only the difference or compare at equal loudness. Older projects open with their ceiling and release and may sound slightly different ([reference](docs/engineering/native-limiter.md)).
- MIX-004 (#172): a new Compressor replaces the old one. Five styles (Clean, Punch, Glue, Opto, Variable-Mu), knee, range, hold, look-ahead, automatic release and makeup, parallel mix, mid or side only, key filters and oversampling. Its knobs are heard while they move, an edit no longer resets it, and automation moves every 32 frames ([ADR-067](docs/decisions/0067-effects-edited-in-place.md)). Older projects open with their values and may sound slightly different. Its panel draws the level, the reduction and the curve while the music plays. The windows of all native effects now use the knobs and colors of KJ.

- INST-003 (#112, G6): Wave Synth has its own panel, with screens for the waveforms, filter, envelopes and LFOs, arcs that show the reach of the modulation, and a drawing area for the user waves as points or harmonics, where one stroke is one undo step. Other devices can register a dedicated panel in the same way ([ADR-068](docs/decisions/0068-dedicated-device-panels.md)).
- INST-003 (#112, A3): Wave Synth uses about 40 % less CPU on heavy patches, with exactly the same sound.
- INST-003 (#112): Wave Synth is comfortable to edit while the music plays. Adding, moving or deleting a note no longer cuts the other sounding notes, and a knob is heard while it moves, with one undo step on release and Escape to go back ([ADR-065](docs/decisions/0065-instruments-edited-in-place.md)). Automation moves every 32 frames whatever the audio block size, so playback and export agree ([ADR-066](docs/decisions/0066-instrument-automation-points.md)). **Load Patch** (`load-patch`) offers 16 sounds at matched loudness: basses, leads, pads, keys and plucks. Up to 64 tracks can use Wave Synth or VST3 instruments, up from 16. Saved projects sound the same.

- KJ says whether a sample sits well where it is. **FITS HERE?** in Item Properties (F2) compares an audio item with the tracks under it and answers "Fits well", "Some clashes", "Many clashes" or "Cannot tell", with the notes and bars that rub, up to three better transpositions, **TRY** to hear one and **APPLY** to take it. It is advice: nothing changes on its own. The new Tempo panel proposes tempos for the recording, plays it with a click, and keeps the one you confirm with the sample. Agents get the same through `assets.set-tempo`, `analysis.fit` (`kj_analyze_fit`, `kj-headless fit`) and a phrase summary in bars, so an a cappella alone is enough to build a beat at another tempo. Analysis also lists every scale that holds the notes, hears 3/4 loops and reports a tempo that moves. Project files move to format 23 ([reference](docs/engineering/sample-fit.md), [accuracy](docs/verification/sample-analysis.md)).

- INST-003 (#112): Wave Synth (`kj.wave-synth`) now responds to MIDI pitch bend (new `bend-range` parameter, 0 to 48 st, default 2), sustain pedal (CC 64), volume (CC 7) and expression (CC 11) with quadratic `(value / 127)²` scaling, plus mod wheel (CC 1) and channel pressure as modulation matrix sources, all smoothly ramped and split-invariant. Retained processor renders and WAV exports now preserve notes held past their written end by the sustain pedal along with their release tails.

- INST-003 (#112, G4): Wave Synth (`kj.wave-synth`) now supports 1 to 8 custom user waves stored as 256 signed 16-bit points or 128 harmonics with amplitude and phase in a versioned opaque state. Added provider operations `wave-set-points`, `wave-set-harmonics`, `wave-set-phases`, `wave-copy`, `wave-set-count` (`devices.invoke`) and queries `wave-points`, `wave-harmonics` (`devices.query` / `kj-headless device-query`). Empty states keep the built-in Sine and Saw waves unchanged.

- #154: KJ hears what a sample contains. **Analyze** under the Sampler waveform shows its notes, likely keys with scores, and tempo, and proposes cuts at phrases, notes or beats to adjust before applying them to consecutive keys. **Match Key** transposes the sample to a chosen key, **Match Root** tunes it to its root. The key follows how a melody unfolds and where it rests, and changes of key are shown as sections. Audio items have the same analysis and **Match Key** in Item Properties (F2), so a vocal track needs no Sampler. Agents have the same through `analysis.asset` (`kj_analyze_asset`, `kj-headless analyze-asset`) and new Sampler operations ([reference](docs/engineering/sample-analysis.md), [accuracy](docs/verification/sample-analysis.md)).

- #146: KJ has an icon and a splash screen. The splash shows the current step, such as "Loading plug-ins 3 of 8", and gives way to the main window when the project is ready or KJ has a question. Projects are read and their plug-ins loaded outside the interface thread, so the window no longer freezes; File > Open shows the same progress in the window. Plug-ins that fail or are missing are named. Live requests get `busy` while a project opens.

- #157: shorter MCP replies. `kj_discover_operations` accepts one `device` and returns only its parameters and operations, with a `parameter` filter and pages. Replies are summaries that name what they leave out, and `detail: "full"` adds everything KJ publishes. Profile flags such as `routing: true` now list devices by name, and need `detail: "full"` for the complete catalogs. `kj-mcp` splits a long note list into several commands of the same batch, says how many items fit when another command is too long, and names the JSON type of an ID sent as a number.

- Wave Synth: phase modulation from oscillator 2 alone no longer reads unset memory, which could make two renders of the same project differ.

- #148: the Render window (File > Render, Ctrl+Alt+R) chooses what to export and how: whole project, time selection or a named section; 16-bit, 24-bit or 32-bit float WAV with optional dither; 44.1 to 96 kHz; a tail that rings out, stops when silent or is cut; name, folder and what to do when the file exists. It shows length and size first, warns about muted and soloed tracks, and reports peak, true peak, loudness and clipping. `kj-headless render`, `export.wav` and `kj_export_wav` have the same options. Defaults sound and measure as before ([ADR-061](docs/decisions/0061-render-options.md)).

- #150: large VST3 plug-ins no longer stop others from loading. The size of an agent's discovery reply used to limit the parameters of all loaded plug-ins together, so the loading order decided which ones worked. Now each plug-in has its own limit, and a refusal names the plug-in with the used and available amounts. When discovery would be too long, the largest devices keep only `parameterCount` and `parametersOmitted`, and the new `devices.describe` (`kj_query` kind `device_type`) reads one device's parameters in pages or by name ([ADR-060](docs/decisions/0060-device-description-budgets.md)).

- #83: agents can describe the tracks, groups, devices, inserts and routing they want, and KJ makes only the changes that are needed (`project.plan`, `project.apply`, `kj-headless plan`). Applying a description twice changes nothing, and what it leaves out stays. A batch can name what it creates, such as `$lead`, and use the name in later operations ([format](docs/engineering/project-descriptions.md)).

- #80: instruments follow automation, pitch bend and MIDI controllers. The lane menu offers every automatable parameter of the track's instrument, and the Piano Roll strip edits pitch bend, pressure and controllers besides velocity. `automation.*` accepts `instrument:PARAMETER` at slot 0, and `sources.set-control` and `sources.replace-control-range` write controls into a source. The Sampler and Poly Synth follow bends (new **Bend Range**), CC 7, CC 11 and the sustain pedal; VST3 instruments receive every controller. MIDI files keep controllers, bends and channel pressure. Project format 22; older projects sound the same ([ADR-058](docs/decisions/0058-instrument-automation-and-midi-controls.md)).

- #40: every audio item has its own pitch and length. `audio-regions.set-time-pitch` changes them independently, from 25% to 400% and two octaves each way, and `audio-regions.set-speed` moves them together as on tape. Item Properties (F2) has Pitch and Length knobs, a Tape switch and Fit to Bars. Project format 21; older projects sound the same.

- #79, #43: one request measures the whole song. `analysis.tracks` (`kj_analyze_tracks`, `kj-headless analyze --table`) returns the mix, every track and every group for each named section or run of bars: peak, level, contribution to the mix, loudness and band energy. It streams a single render, so songs longer than two minutes and more than eight tracks fit.

- #81: sidechain. The native compressor and gate can listen to another track or group. The effect panel has a source list and a PRE/POST switch: PRE hears the source before its fader and mute, so a muted ghost kick still ducks the bass, POST follows them. `inserts.set-key` does the same for agents, `routing.list` reports `key` and discovery marks `keyInput`. The key stays aligned with the signal when either side has latency. Project format 20 ([ADR-055](docs/decisions/0055-sidechain-keys.md)).

- #117: rhythm without point lists. The new `kj.step-gate` effect opens and closes on the grid with 16 or 32 steps, each with its level and length, and follows tempo changes and ramps. `kj.delay` has `sync` for note values. Automation segments bend (`curve` on a point, Shift+drag in the desktop), and `automation.repeat-range` or Repeat Time Selection copies a stretch of a lane up to N times. Project format 19; older projects load with straight segments. Update `kj-mcp` with KJ to send curves ([ADR-054](docs/decisions/0054-grid-effects-and-automation-shapes.md)).

- #101: native effects store, show and automate real units. Gate, compressor, filter, EQ, delay, reverb, limiter and distortion use Hz, ms, dB and ratios instead of 0 to 1 positions. Projects and automation convert on opening and sound the same; an earlier KJ shows the converted effects as unavailable. `inserts.set-parameter`, `devices.set-parameter` and automation points accept a number with its unit (`120hz`, `-6db`), and discovery publishes `scale`. Clients that sent positions must send real values, and `kj-mcp` must be updated with KJ to send units in automation points. The filter response and the new EQ shape (Bell, Low Shelf, High Shelf) are choices. Native effects open a panel of knobs in the desktop ([ADR-053](docs/decisions/0053-device-parameters-in-real-units.md)).

- KJ no longer ships the old example projects (Evening Study, Harbor Signals, Lantern Crossing, Copper Coast, After Hours and Yard Signal). Their **File** menu entries, their copies beside `KJ.exe` and the `--demo` option are gone; an old shortcut with `--demo` opens an empty project. The files remain in `tests/fixtures` for the tests.

- INST-003 (#112, round 1): added `kj.wave-synth` (Wave Synth), a retained polyphonic wavetable synthesizer (`providers/native/wave_synth/`) with 110 parameters, 24-level band-limited tables, 3 oscillators (Sine, Triangle, Saw, Pulse, User morph Sine→Saw) with up to 8-voice unison, phase modulation (3→2, 3→1, 2→1), sub, colored noise, Padé drive, trapezoidal SVF (Low 12/24, Band 12, High 12, Notch), 3 exponential envelopes, 2 free/tempo-synced LFOs, an 8-slot modulation matrix, Poly/Mono/Legato modes with glide, lock-free live parameter delivery (`deliver()`), standalone benchmark `kj-wave-synth-bench`, and the H1 x64 MXCSR FTZ/DAZ subnormal guard in `mix_stereo_impl`. See [Wave Synth](docs/engineering/native-wave-synth.md) and `tests/fixtures/wave-synth-showcase.kj`. Knobs and lanes for cutoff and LFO rates are logarithmic; detune, envelope times, fade and glide use the new `quadratic` descriptor `scale`. Custom user waves, pitch bend and the sustain pedal are not supported yet.

- #78: agents can save and export. With the new `project.save` scope, `project.save` (`kj_project_save`) writes the project's own file and `project.save-as` (`kj_project_save_as`) asks the musician to save under a proposed file name. With `audio.export`, `export.wav` (`kj_export_wav`) exports a WAV after one confirmation and reports progress through `files.status`. Clients never choose a folder and never replace a file ([ADR-051](docs/decisions/0051-agent-save-and-export.md)). `session.describe` adds `fileName` and `saveAsRequired`.

- #82: named sections and point markers in the project, with `markers.*` operations, `markers.list`, a SECTIONS lane in the arrangement (Alt+K adds one) and undo. Renders, analyses and exports accept a section name, also with `--section` in `kj-headless`. Project format 18; older projects migrate without markers ([ADR-052](docs/decisions/0052-named-sections.md)).

- AUTO-001: the arrangement shows and edits the volume automation of groups and the master below the last track, in automation mode and in Automation Lanes. Lane headers show the value at the playhead, and a dragged point shows its own. In the mixer an A light marks automated channels and opens their lanes, and an arrow beside the fader follows the volume lane. Note and sample previews now play through the master fader; Edit > Previews Follow Automation also applies the volume automation at the playhead.

- #124: volume automation on a track, group or the master is now a gain stage in series before the fader, so the fader always scales the result and `-inf` silences the channel. Before, a volume lane replaced the fader. Projects that have both a volume lane and a fader away from 0 dB sound different; set that fader to 0 dB to hear the lane alone. Dragging a track, group or master fader, a pan knob or a send level is heard at once, still commits one undo step on release, and Escape cancels it. Group and send level changes ramp over 5 ms like the other levels.

- #79 (partial): `analysis.submit` and `kj_analyze_audio` accept `events`, which adds the frame and tick of each attack found by `onsets` and `transients` (`--events` in `kj-headless`), so an agent can compare what sounds with the written notes. Analyzer discovery reports `reportsEvents` and `maxEvents`.

- #96: a pending connection or audio import request shows a button in the footer that opens its approval dialog, and waits five minutes instead of one. `session.disconnect` (`kj_disconnect`) withdraws a pending request and frees the pairing slot at once. `kj-mcp` accepts the window the desktop reports; update the worker together with KJ, because earlier workers accept only 60 seconds.

- #118: live `assets.import-files` and `kj_assets_import_files` import up to 64 audio files (2 GiB in total) after one confirmation that lists every path, size and format. The import is one undo step, and one refused file imports nothing and is named. Earlier `kj-mcp` builds refuse a desktop with this method, so update both.

- #73: a command refused while a batch is applied names its index and operation in the message, in `kj-headless` and live sessions, and live errors carry structured `details` with `command`, `operation` and, for an unreadable field, `field`, `received` and `expected`.

- #119: added the `onsets` analyzer (headless, live and MCP), which finds attacks by spectral change also in dense or limited mixes. The `transients` analyzer's discovery description states that dense or heavily limited mixes report few attacks, with a fixture that documents it.

- #75: the `kj-daw` skill has a recipe from an empty project to the first loop, run unchanged by `tests/mcp/import_workflow.py`, and says how to register the server.

- #75, #114: `kj_discover_operations` without options lists every current operation and device type by name instead of the 37 timing operations. Listings name `omittedOperations` and `omittedSections`. Note, automation point and ID list fields are described with the JSON the worker accepts and a valid example.

- #115: failed audio jobs report `message` and, for exceeded budgets, `details` with `limit`, `actual` and `maximum`. Renders past the project extent are refused at submission, naming both ticks.

- #116: `transport.status` reports `preparation: device-not-opened` until KJ first tries to open the audio device; `device-unavailable` now means that attempt failed or the device was lost.

- #76: the Sampler plays two-channel samples in stereo. The new Stereo switch is on for new Samplers; existing projects keep the mono sum and render the same. Instrument discovery reports `outputs` 2 for stereo instruments, including VST3.

- #77: `transaction.commit` and `kj_commit_transaction` accept an optional `step` name. Consecutive commits with the same name undo and redo as one step, which the Edit menu and `session.describe` (`undoStep`, `redoStep`) show. Undo keeps up to 128 steps instead of 32, within a memory budget; a saved project keeps the newest 32.

- PLUGIN-002: isolated VST3 plug-ins keep running when an edit does not change them. Editing notes, tempo or another device replaces only the schedule; a plug-in restarts only when its own state, the output rate or a removed automation requires it. Removing an effect parameter's automation now restores the parameter's committed value during playback.

- #73 (partial): `kj-mcp` argument validation errors carry structured `details` (`command` in batches, `operation`, `field`, `received` truncated to 80 characters and `expected`) and mirror them in `message`, with `automationPoints` exposed as an array of `{tick, value}` integer objects; `read_batch` prefixes parse errors with command index and operation name while preserving `ErrorCode`, and `decode_parameter` names the accepted forms (`b:0`, `b:1`, `i:<integer>`, `f:<decimal>`).

- ANALYSIS-001 / #79 (partial): independently validated `transients` at 44.1 and 48 kHz (`tests/unit/transient_validation.cpp`), added an optional generic event list (capped at 4,096 events with `total` and `truncated`) to `ListeningAnalyzer`, and added `--events` to `kj-headless analyze ... --analyzers` reporting each event's frame and `TempoIndex` project tick while keeping output without `--events` byte-identical.

- MIX-003 / #81 (partial): added 0 to +24 dB `makeup` gain (default 0 dB, sample-identical on earlier projects) to `kj.compressor`, added stereo-linked 4x oversampled true-peak look-ahead limiter `kj.limiter` (reporting look-ahead latency for PDC) and 4x oversampled waveshaping `kj.distortion` (`drive`, non-automatable `curve` choice Soft Clip / Hard Clip / Fold, `tone`, `output`) under `providers/native/`, leaving `kj.drive` unchanged.

- MIDI-004 ([ADR-050](docs/decisions/0050-standard-midi-files.md)): added Standard MIDI File (`.mid`) parser, command-based importer and format-1 writer (`modules/api/midi_file.cpp`), exposed via `kj-headless import-midi PROJECT MIDI OUTPUT [--report]` (formats 0 and 1, PPQ timing, multi-commit batching above 8,192 notes, explicit dropped-event report) and `kj-headless export-midi PROJECT MIDI` (format 1 at 960 PPQ, refusing overwrites and continuous tempo ramps).

- #95: `kj_discover_operations` with one `operation` returns only that operation's schema and limits, without `instrumentTypes` or `effectTypes`, so its size no longer grows with registered providers; every reply lists its `sections`.

- #98: live `automation.list` and MCP `kj_query` kind `automation` accept an optional `channel` (track, group or `0` for the master) that returns only that channel's lanes, also at checkpoints.

- #99: added `sources.remove-unused` (routing profile) to remove every MIDI source that no clip or pattern lane references. `tracks.remove` and `clips.remove` keep sources, so a batch that pairs them cleans up in one transaction and undo step.

- #97: live `tempo.list` and MCP `tempos` reads report each point's `ramp` flag; `field_coverage.py` checks it against the stored record.

- #94: live `permission` errors name the missing scope and carry `details.required` and `details.granted`; `kj-mcp` passes them through.

- #100: the Sampler's Slice by Velocity description states the velocity-to-slice mapping (pinned by a unit test), and Drive's control label says it is gain into a hard clip at 0 dBFS.

- ASSET-002 / #71 ([ADR-046](docs/decisions/0046-authorized-audio-asset-import.md)): authorized local audio asset import behind the explicit `assets.import` scope (requiring `project.write` and `project.read`) and per-request desktop confirmation showing absolute path, size and detected format before decoding; pinned handle TOCTOU protection (`StagedAudioImport`), live `assets.import` / `assets.import-status` / `assets.import-cancel`, MCP `kj_assets_import` and `kj-headless import-audio ... --report`.

- MIDI-003 (#72): added bulk MIDI note operations `sources.add-notes`, `midi.add-notes`, `sources.replace-notes` and `midi.replace-notes` with compact `start,duration,pitch,velocity;...` records, atomic index-reporting validation, input-order created IDs and a typed `noteList` 4-tuple array schema in discovery and `kj-mcp`.

- AUDIO-004 (#74, [ADR-047](docs/decisions/0047-windowed-render-budgets.md)): retained production renders over explicit tick ranges warm retained processors over a bounded 2–10 s pre-roll window instead of rendering from frame zero, charging duration, occurrence and work budgets only to the active window, and every render `limit` error now names the limit, actual value and threshold.

- HISTORY-002 increment 3 ([ADR-042](docs/decisions/0042-three-way-combination.md)): widened three-way combination (`kj-headless combine` and live/MCP history `combine`) to cover track, insert and pattern-lane reordering (with both-sides reorder conflicts), adding/removing inserts and groups, audio items and takes, patterns and pattern lanes, instrument assignment and tempo ramps.

- MCP-001 ([ADR-045](docs/decisions/0045-native-mcp-worker.md)): the standalone Go worker `kj-mcp.exe` replaces the Python MCP adapter. Claude Code and Codex launch one executable, with no Python installation; tools are generated from the desktop's typed discovery after approval. Reconfigure clients that ran `python -m kj_mcp` ([setup](docs/engineering/mcp.md)). The Windows CI package includes the worker, its agent skill and its licenses.

- ENGINE-001 phase 1 ([ADR-044](docs/decisions/0044-parallel-processing-graph.md)): derived the prepared mix dependency graph (`kj-headless graph PROJECT`) and added a serial per-node offline benchmark reporting critical-path time and theoretical speed-up (`kj-headless bench PROJECT`) with sample-by-sample parity against normal production rendering.

- TIME-002 core ([ADR-043](docs/decisions/0043-continuous-tempo-ramps.md)): linear tempo ramps between tempo points with closed-form `TempoIndex` integration and inverse, format 17 (with format 16 migration), `tempo.set-ramp` in discovery and semantic diff support.

- ANALYSIS-001: independently validated `loudness` (ITU-R BS.1770-4, EBU Tech 3341/3342), `bands` (naive DFT and analytic references) and `stereo` (closed-form cases) in `tests/unit/listening_validation.cpp` and [docs/verification/listening-analysis-validation.md](docs/verification/listening-analysis-validation.md); fixed incomplete trailing sub-block weighting in 400 ms / 3 s loudness windows and `>=` LRA relative gating.

- HISTORY-002 increment 2 ([ADR-042](docs/decisions/0042-three-way-combination.md)): `kj-headless combine BASE OURS THEIRS [--take KEYS]` and the history operation `combine` (live and `kj_history`) plan a three-way combination as ordered public operations, with conflicts and unsupported changes listed instead of guessed.

- HISTORY-002: the history operation `compare` gives live clients and `kj_history` the semantic diff from a checkpoint to another checkpoint or the working music.

- HISTORY-002 increment 1 ([ADR-041](docs/decisions/0041-semantic-project-diff.md)): `kj-headless diff PROJECT_A PROJECT_B` lists entities added, removed or changed with each field's before and after value.

- ANALYSIS-001: listening analyzers stream their input, so `kj-headless analyze --stereo --analyzers` measures production renders up to the two-hour export limit.

- ANALYSIS-001: live `analysis.submit ... stems` and MCP `kj_analyze_audio(stems=...)` analyze tracks soloed through their own chain; they also require `audio.render`.

- ANALYSIS-001: `kj-headless analyze --stems` measures each track soloed through its own chain and reports its band contribution to the mix and the band balance of every pair.

- ANALYSIS-001: live clients and MCP agents run listening analyzers through `analysis.submit` and `kj_analyze_audio` (`analyzers`, `bars`, `compare_render_id`); `audio.discover` lists them.

- ANALYSIS-001 increment 1 ([ADR-040](docs/decisions/0040-listening-analysis.md)): versioned listening analyzers `loudness` (BS.1770-4 LUFS, EBU loudness range, true peak), `bands` (ten named bands, centroid, tilt) and `stereo` (correlation, mid/side, width, mono loss, per-band correlation), per bar and as an A/B comparison through `kj-headless analyze --analyzers` and `discover-analyzers`.

- API-011: provider-declared device queries are available to live clients as `devices.query` and to MCP agents as `kj_query` kind `device_operation`, pinned to a revision; queries that read audio require `audio.analyze`.

- API-010 provider-defined semantic operations ([ADR-036](docs/decisions/0036-provider-semantic-operations.md)): providers declare typed mutations and queries, published in discovery and run through `devices.invoke`, `inserts.invoke`, `kj-headless device-query` and `insert-query`. The Sampler detects the root note of its sample and can match Root Note and Fine Tune to it.

- Piano roll typing keyboard in the FL Studio layout with octave shift, held-key highlighting, step input and live key recording (Ctrl+E / Rec), Ctrl+Q quantize and note audition while grabbing or transposing notes by drag.

- UX-002 and MIX-002 follow-up: Ctrl+wheel, the zoom buttons and View > Zoom keep the yellow play cursor in place. FX chains, plug-in editors, Audio Settings and alerts float over the main window, so KJ has one taskbar and Alt+Tab entry. VST3 plug-ins are discovered automatically in the background and load on first use or when a project needs them, replacing the approval window ([ADR-030](docs/decisions/0030-automatic-plugin-discovery.md)).

- Added PLUGIN-001 Windows x64 VST3 instrument discovery, per-session admission, original editors, canonical sound checkpoints, playback and production stereo WAV output. See the [instrument workflow](docs/engineering/vst3-instruments.md).

- Added RT-001 retained stereo processing with owner-thread lifecycle support, asynchronous preparation, pending transport intent, independent audition and coordinated shutdown. Verification of the retained foundation uses isolated instruments.

- Added EXPORT-001 streamed stereo PCM16 WAV export, native progress and cancellation, and explicit local overwrite controls. The desktop full-arrangement and headless stereo routes support long schedules. Historical mono and retained analysis keep their existing limits.

- Added PATTERN-002 multi-instrument patterns, the Channel Rack, canonical MIDI step editing and pattern loop preview. Whole-pattern placements support linked repetition and independent fills. Format 7 reads formats 1–6. The patterns discovery profile extends Windows IPC, MCP and headless workflows.

- Corrected instrument ownership in ARCH-001. Native providers are catalog-registered, playback dispatches prepared provider blocks, the editor uses descriptors, and format 5 retains unavailable device state. Numeric instrument operations and the historical project readers remain available.

- Added INST-001 Poly Synth and Reference Sine slots, track-context audition, and a native instrument editor. Project format 4 preserves typed instruments and mixer state and migrates older formats by copy.
- Added MIX-001 stereo track gain, pan, mute and solo, master gain, signal meters, stereo WAV export and candidate/committed stereo analysis. Legacy mono reference rendering remains available. Copper Coast demonstrates the mixer and native instruments in an editable arrangement.

- Added TIME-001 stepped tempo and meter maps, a collapsible arrangement conductor, meter-aware navigation, and integrated transport time, playback and export. Format 3 reads formats 1 and 2 through copy-based migration. Eight timing operations and revision-bound timing queries are available via the shared API, Windows IPC and MCP. Lantern Crossing demonstrates the feature in an editable arrangement.

- Added reusable single-lane MIDI patterns, shared piano-roll editing, linked duplication, Make Unique, and an editable 16-bar example. Format 2 persists source relationships, with copy-based format 1 migration. Source operations and revision-bound pages are available over the existing Windows live API and MCP.

- Added coordinated project saves, explicit recovery of interrupted publication, read-only opening when a writer is unavailable, and a headless recovery command.

- Added revision-pinned reference rendering and scoped signal analysis over Windows IPC and MCP, including uncommitted transaction candidates. Added headless time-domain analysis.

- Added separately authorized live transport and device observation plus explicit play, pause, stop and seek through Windows IPC and MCP.

- Added the optional Windows MCP stdio adapter for authorized queries, preview, atomic MIDI writes and shared history in the open desktop session.

- Added Windows local session access with explicit read or edit approval, revisioned queries, preview, atomic MIDI transactions and shared undo/redo.
- Added repository Git governance and a pull request template for sequential engineering increments.

- Added typed group note movement, start quantization and duplication, with structured discovery and desktop/API parity checks.
- Added overlap selection, more usable short-note handles, demo copy opening and build provenance through Help → About KJ.

- Replaced the persistent Inspector pane with on-demand properties. Piano roll clicks now insert and audition notes directly, and piano keys preview pitch without editing the project.

- Added the Windows JUCE MIDI workspace with arrangement, piano roll, velocity editing, inspector, light and dark themes and desktop save/reopen.
- Added live polyphonic reference playback, device settings, WAV export and shared clip rename, resize and duplicate commands.
- Relicensed KJ under AGPL-3.0-only, aligning with the open-source licensing option for JUCE 8.0.13.

## 0.1.0-alpha.1

- Established a modular, desktop-independent C++20 baseline.
- Added dynamic MIDI tracks, clips and notes, transactional preview and commit, revision conflicts and bounded in-session undo/redo.
- Added versioned project files, headless discovery and editing, and bounded offline WAV rendering.
- Added a product charter, domain contracts, acceptance matrix, pinned test dependency and verification workflow.
