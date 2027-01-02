# Architecture decision records

| Record | Scope | Status |
| --- | --- | --- |
| [ADR-001](0001-build-framework-and-licensing.md) | Build, framework, desktop rendering and licensing | Accepted. Licensing superseded by ADR-006 |
| [ADR-002](0002-model-time-and-identity.md) | Canonical model, time, IDs and module ownership | Baseline accepted |
| [ADR-003](0003-commands-transactions-and-persistence.md) | Command architecture, transactions and persistence | Baseline accepted |
| [ADR-004](0004-audio-and-plugin-boundaries.md) | Audio domain, scheduler and plugin hosting | Reference accepted; host proposal |
| [ADR-005](0005-scripting-and-mcp.md) | Runtime isolation and MCP | Superseded: scripting by ADR-085, MCP by ADR-045 |
| [ADR-006](0006-agpl-licensing.md) | KJ license and JUCE open-source licensing option | Owner approved |
| [ADR-007](0007-desktop-workspace-and-playback.md) | JUCE workspace, transaction routing and playback bridge | Implemented for MIDI |
| [ADR-008](0008-authorized-local-session-access.md) | Same-session control, Windows IPC and scoped grants | Implemented for Windows |
| [ADR-010](0010-authorized-live-transport.md) | Shared runtime controller, separate scopes and callback publication | Implemented for Windows |
| [ADR-011](0011-immutable-offline-audio-jobs.md) | Revision/candidate ownership, asynchronous rendering and analysis | Implemented for Windows live IPC and core |
| [ADR-012](0012-recoverable-project-publication.md) | Project writer ownership and recoverable publication | Implemented for local project files |
| [ADR-013](0013-midi-sources-and-placements.md) | Reusable MIDI sources, placement identity and format 2 | Implemented for single-lane MIDI |
| [ADR-014](0014-project-timing-maps.md) | Project tempo and meter maps, exact endpoints and format 3 | Implemented for stepped MIDI timing |
| [ADR-015](0015-native-track-processing.md) | Typed instruments, serial track processing and reference compatibility | Implemented for native MIDI production |
| [ADR-016](0016-device-provider-boundaries.md) | Explicit provider composition, generic device state and block dispatch | Accepted. Supersedes concrete device ownership in ADR-015 |
| [ADR-017](0017-immutable-audio-assets.md) | Typed audio manifest and immutable companion store | Implemented for the local asset storage checkpoint |
| [ADR-018](0018-device-audio-resources.md) | Declared immutable audio resource bindings and preparation | Implemented as a provider-independent contract |
| [ADR-019](0019-multi-instrument-patterns.md) | Multi-instrument pattern ownership and placement | Implemented, PATTERN-002 |
| [ADR-020](0020-streamed-production-export.md) | Shared production blocks, long occurrence plans and local WAV publication | Implemented |
| [ADR-021](0021-retained-processors.md) | Retained stereo processing and thread ownership | PARTIAL, RT-001. Admission boundary superseded by ADR-022 |
| [ADR-022](0022-processor-lifecycle.md) | Owner dispatch, retirement and shutdown | Implemented |
| [ADR-023](0023-vst3-instrument-admission.md) | Windows VST3 admission, immutable catalog views and editor checkpoints | Implemented, PLUGIN-001 VERIFY. Permission step superseded by ADR-030 |
| [ADR-024](0024-serial-routing.md) | Serial stereo routing, format 8 and additive discovery | Implemented, ROUTE-001 |
| [ADR-025](0025-track-lanes.md) | Format 9 track hierarchy and whole-file audio placement | Implemented, UX-001 |
| [ADR-026](0026-desktop-audio-import.md) | Portable desktop audio conversion and shared media budget | Implemented, ASSET-001 |
| [ADR-027](0027-track-reparenting.md) | Atomic track subtree moves and routing discovery | Implemented, UX-001 |
| [ADR-028](0028-audio-regions-and-track-order.md) | Format 10 audio regions, clip splitting and track ordering | Implemented, UX-002 |
| [ADR-029](0029-processor-effects.md) | Processor effects with device state in insert chains | Implemented, MIX-002 |
| [ADR-030](0030-automatic-plugin-discovery.md) | Automatic VST3 discovery and loading on first use, replacing the permission step | Implemented, MIX-002 |
| [ADR-031](0031-serial-compensation-proposal.md) | Serial compensation and transport epochs | Owner accepted for phased work. Phase 1 implemented, MIX-002 |
| [ADR-032](0032-checkpoints-and-variants.md) | Whole-project checkpoints and named variants in a sibling history directory | Implemented, HISTORY-001 |
| [ADR-033](0033-audio-device-systems.md) | ASIO and JACK device systems and remembered audio settings | Implemented, AUDIO-003 |
| [ADR-034](0034-item-takes.md) | Item takes: take gain and normalization, multiple takes for comping, take FX later | Implemented, AUDIO-002 |
| [ADR-035](0035-sampler-editing.md) | Sampler schema 2 editing and audio position hints for generic editors | Implemented, INST-002 |
| [ADR-036](0036-provider-semantic-operations.md) | Provider-defined semantic operations discovered and invoked generically | Owner accepted, implemented by API-010 |
| [ADR-037](0037-live-musical-history.md) | Scoped musical history and historical observation | Implemented, API-008 VERIFY |
| [ADR-038](0038-host-rendered-derived-media.md) | Host-rendered derived media: public glue rendered and admitted inside one command | Accepted, implemented, API-007 |
| [ADR-039](0039-device-parameter-semantics.md) | Device parameter semantics, published rules and automation capability; batch-level device validation | Accepted, implemented, DEVICE-001; DEVICE-002 VERIFY |
| [ADR-040](0040-listening-analysis.md) | Versioned analyzers for loudness, bands, stereo, comparison and stems, segmented by musical time | Accepted, ANALYSIS-001 |
| [ADR-041](0041-semantic-project-diff.md) | Semantic project comparison keyed by entity and field | Accepted, HISTORY-002 increment 1 |
| [ADR-042](0042-three-way-combination.md) | Three-way combination returned as a proposed transaction | Accepted, HISTORY-002 increment 2 |
| [ADR-043](0043-continuous-tempo-ramps.md) | Linear tempo ramps, closed-form integration and format 17 | Proposed, TIME-002 core |
| [ADR-044](0044-parallel-processing-graph.md) | Processing graph measurement and parallel scheduler options | Proposed, ENGINE-001 phase 1 |
| [ADR-045](0045-native-mcp-worker.md) | Independently updatable Go MCP worker and typed live discovery | Accepted, implemented, MCP-001 |
| [ADR-046](0046-authorized-audio-asset-import.md) | Authorized audio asset import behind `assets.import` scope and desktop confirmation | Proposed, implemented, #71 |
| [ADR-047](0047-windowed-render-budgets.md) | Windowed render budgets, bounded processor pre-roll and descriptive limit errors | Proposed, AUDIO-004 (#74) |
| [ADR-048](0048-audio-only-tracks.md) | Audio-only tracks through a reserved device type | Proposed, implemented, UX-003 |
| [ADR-049](0049-vst3-process-isolation.md) | Per-instance VST3 child, measured audio transport and fault policy | Proposed, instruments and effects implemented, PLUGIN-002 |
| [ADR-050](0050-standard-midi-files.md) | Standard MIDI File import and export | Proposed, headless notes, tempo, meter and controls (ADR-058) implemented, MIDI-004 |
| [ADR-051](0051-agent-save-and-export.md) | Save, Save As and WAV export requested by an agent and confirmed in KJ | Proposed, implemented, #78 |
| [ADR-052](0052-named-sections.md) | Named sections, ranges by name and format 18 | Proposed, implemented, #82 |
| [ADR-053](0053-device-parameters-in-real-units.md) | Device parameters and automation in real units, with conversion of saved projects | Proposed, implemented, #101 |
| [ADR-054](0054-grid-effects-and-automation-shapes.md) | Musical clock for processors, step gate, synchronized delay, automation curves, repeated ranges and format 19 | Proposed, implemented, #117 |
| [ADR-055](0055-sidechain-keys.md) | Sidechain keys for native effects, Pre/Post tap, channel order, key alignment and format 20 | Proposed, implemented, #81 |
| [ADR-056](0056-track-table.md) | One streamed render measures every track, group and the mix per section | Accepted, ANALYSIS-001 |
| [ADR-057](0057-region-pitch-and-stretch.md) | Independent pitch and length of audio regions, Signalsmith Stretch, format 21 | Accepted, #40 |
| [ADR-058](0058-instrument-automation-and-midi-controls.md) | Instrument parameter lanes, pitch bend and controllers in sources, format 22 | Accepted, #80 |
| [ADR-059](0059-project-descriptions.md) | Project descriptions as minimal edits, names inside a batch | Accepted, #83 |
| [ADR-060](0060-device-description-budgets.md) | Separate budgets for loading plug-ins and describing them | Accepted, #150 |
| [ADR-061](0061-render-options.md) | Render window, WAV sample formats, dither, tail and export measurements | Proposed, implemented, #148 |
| [ADR-062](0062-sample-analysis.md) | Notes, likely keys, phrases and tempo of an audio asset, and their use in the Sampler | Proposed, implemented, #154 |
| [ADR-063](0063-confirmed-tempo-and-fit-advice.md) | Confirmed tempo of a recording, musical positions and scales, advice on whether an item fits its base | Proposed, implemented, ANALYSIS-003 |
| [ADR-064](0064-windows-request-notifications.md) | Windows notifications for pending connection, import, save and export requests | Proposed, #131, #184 |
| [ADR-065](0065-instruments-edited-in-place.md) | Live parameter changes, knob previews and held notes across edits; 64 retained instrument tracks | Proposed, implemented, INST-003 |
| [ADR-066](0066-instrument-automation-points.md) | Automation of retained instruments as points every 32 frames | Proposed, implemented, INST-003 |
| [ADR-067](0067-effects-edited-in-place.md) | Effects edited in place, automation points for effects, live readings, listening controls | Proposed, implemented, MIX-004 |
| [ADR-068](0068-dedicated-device-panels.md) | Dedicated device panels, registered at the desktop composition root | Proposed, implemented, INST-003 |
| [ADR-069](0069-allow-all-in-this-session.md) | Allow All in This Session: one answer for every later request of a connected client | Proposed, implemented, #179 |
| [ADR-070](0070-audible-effect-tails.md) | Exports follow audible effect tails for up to 60 seconds and report a cut | Proposed, implemented, #186 |
| [ADR-071](0071-tools-listed-before-approval.md) | `kj-mcp` lists every tool before approval from a description shipped with it | Proposed, implemented, #155 |
| [ADR-072](0072-signals-of-running-effects.md) | Signals and spectra of running effects, compared channels, gestures over several parameters, renamed parameters | Proposed, implemented, MIX-006 |
| [ADR-073](0073-solo-is-for-listening.md) | Solo outside revision, undo and export, and a list of what changed after a revision | Proposed, implemented, #151 |
| [ADR-074](0074-separate-track-files.md) | Separate files for tracks and groups, before and after effects, in one new folder | Proposed, implemented, #149 |
| [ADR-075](0075-render-to-audio.md) | A track, group or master rendered into its own project as one edit | Proposed, implemented, #152 |
| [ADR-076](0076-several-sends-per-track.md) | Up to eight sends per track, before or after the fader; format 24 | Proposed, implemented, #153 |
| [ADR-078](0078-readable-device-values.md) | Current device values in the device's own words, and the value behind a text | Proposed, implemented, #111 |
| [ADR-079](0079-device-presets.md) | Presets of any device in a library of the user | Proposed, implemented, #111 |
| [ADR-080](0080-preset-files.md) | Preset files that other hosts read | Proposed, implemented, #111 |
| [ADR-081](0081-autosave.md) | Autosave as recovery copies outside the project | Proposed, implemented, #196 |
| [ADR-082](0082-shared-typed-operations-and-queries.md) | Typed operation fields, `creates`, private candidates and one module for project reads | Implemented, package S2 of #133 |
| [ADR-083](0083-script-binding-and-linux-sandbox.md) | Lua binding generated from the registries, system call filter on Linux | Implemented, package S3 of #133 |
| [ADR-084](0084-scripts-in-the-open-project.md) | Scripts with the grant of their client, one run per project, app container on Windows | Implemented, package S4 of #133 |
| [ADR-085](0085-lua-script-process.md) | Lua 5.5 in one process per run, frame protocol and time limits | Accepted, package S1 of #133 |
| [ADR-086](0086-saving-older-projects-in-place.md) | Saving an older project to its own file, with the original kept beside it | Proposed, implemented, PERSIST-003 |
| [ADR-087](0087-pattern-loop-tempo.md) | A pattern loops at the tempo where it is used, with another for listening | Proposed, implemented, #189 |
| [ADR-088](0088-audio-in-running-instruments.md) | Bound audio for running instruments, grouped choices, sounds and kits as new tracks | Proposed, implemented, INST-004 |
| [ADR-089](0089-notes-for-effects.md) | Notes of a track that play an effect, with the recent past after a jump | Proposed, implemented, MIX-009 |
| [ADR-090](0090-one-copy-of-each-recording.md) | Recordings kept once in memory, a budget that follows the computer, exports without their own limit | Proposed, implemented, AUDIO-006 |
| [ADR-091](0091-a-parent-track-carries-its-children.md) | A parent track processes its children, outputs may name the parent, format 26 | Accepted, implemented, ROUTE-004 |
| [ADR-092](0092-track-polarity.md) | A polarity switch on each track, before its effects, format 27 | Proposed, implemented, MIX-010 |
| [ADR-093](0093-roles-and-relations.md) | Roles of tracks and relations between them in the project, format 28 | Proposed, implemented, ROUTE-005 |
| [ADR-094](0094-a-folder-for-each-new-project.md) | A folder for each project that an agent saves first, and one question about it | Proposed, implemented, #219 |
| [ADR-095](0095-calls-take-turns.md) | Calls to the MCP worker wait their turn instead of getting `busy` | Implemented |
| [ADR-096](0096-audio-in-effects.md) | Project audio in effects, delivered while they run, format 29 | Proposed, implemented, MIX-011 |
| [ADR-097](0097-snap-point-and-complete-item-edits.md) | A snap point for audio items, edits that carry a whole item, optional fields, format 30 | Proposed, implemented, #222 |
| [ADR-098](0098-instruments-from-audio-items.md) | An instrument from an audio item, described by its provider | Proposed, implemented, #223 |
| [ADR-099](0099-short-replies.md) | Compact reads and short receipts on request | Proposed, implemented, #228 |
| [ADR-100](0100-open-plug-in-windows-and-agents.md) | Open plug-in windows do not stop an agent's renders, and refusals name them | Proposed, implemented, #245 |
| [ADR-101](0101-recording-with-low-latency.md) | Recording, monitoring with a delay budget, measured round trip, format 31 | Proposed, implemented, AUDIO-005 |
| [ADR-102](0102-live-midi-input.md) | Live MIDI input timing, queue ownership and release | Proposed, MIDI-IO-001 |
| [ADR-103](0103-cpu-load-of-devices.md) | CPU load of each device in live playback, renders refused before a plug-in starts | Proposed, implemented, #156 |
| [ADR-104](0104-one-switch-for-a-whole-chain.md) | One switch for all the effects of a track, group or the master, format 32 | Proposed, implemented, #252 |
| [ADR-105](0105-device-labels.md) | Labels for settings that KJ cannot read, with a mark when they may be old, format 34 | Proposed, implemented, #244 |
| [ADR-106](0106-midi-recording.md) | MIDI recording on the audio clock | Proposed, #170 and #253 |
| [ADR-110](0110-fit-rhythm-and-candidates.md) | Rhythm fit for unpitched material, Wave Synth written notes and multi-candidate comparison | Proposed, implemented, #225 |
| [ADR-111](0111-audio-export-formats.md) | Audio export formats (FLAC, OGG Vorbis and MP3), pinned encoders and single-pass tail hold-back | Proposed, implemented, #255 |
| [ADR-115](0115-sample-library.md) | A library of the user's sounds, in their own folders, with one permission for agents | Proposed, first part implemented, #249 |
| [ADR-116](0116-detected-tags-of-library-sounds.md) | Kind, class, root, key and tempo of library sounds with measured confidence, corrections and filters | Proposed, implemented, #249 |
| [ADR-117](0117-punch-and-loop-recording.md) | Punch and loop recording in the time selection, every pass a take of one item | Proposed, implemented, #197 |
| [ADR-118](0118-variants-of-parts.md) | Variants of parts, tracks and sections stored in the project, active content where it is today | In development, VARIANT-001 |
| [ADR-119](0119-compact-history.md) | History as patches in one append-only file, with thinning and migration | In development, HISTORY-005 |
| [ADR-120](0120-song-switch-in-the-open-session.md) | A song switch as one undo step that keeps playback and grants | Implemented, HISTORY-006 |
| [ADR-121](0121-presets-that-keep-their-sound.md) | A preset names its sounds, the library keeps them, applying brings them back | Proposed, implemented, #249, #210. Replaces the bound audio rule of ADR-079 |
| [ADR-122](0122-a-version-takes-over-while-it-plays.md) | A worker catches up with the song, then a short fade starts the new version | Implemented on the desktop, HISTORY-006 |
| [ADR-123](0123-plug-ins-keep-held-notes.md) | VST3 instruments keep held notes across edits and versions, and start again only for another tempo | Implemented, HISTORY-006 |
| [ADR-124](0124-a-dropped-sound-is-heard.md) | A file dropped on an instrument loads there, and its binding names the level that must be up | Proposed, implemented, #249 |
| [ADR-125](0125-a-plug-in-edit-needs-a-cause.md) | A plug-in state is an edit only after input, a gesture or Apply | Proposed, implemented, #244 |
| [ADR-126](0126-external-midi-output.md) | Track MIDI output and device timing | Proposed, #170 C |
| [ADR-127](0127-midi-clock-sending.md) | MIDI clock sending and transport | Proposed, #170 D |
| [ADR-128](0128-variants-of-the-sound.md) | Variants of the sound of a track, group, master or mix | In development, VARIANT-001 |
| [ADR-129](0129-two-mixes-side-by-side.md) | Two mixes rendered and heard side by side with Level Match | In development, VARIANT-004 |
| [ADR-130](0130-playback-from-the-disk.md) | Recordings that do not fit in memory play from the disk | Proposed, implemented, AUDIO-010 |
| [ADR-131](0131-versions-in-one-render.md) | Several versions of a song in one render | In development, VARIANT-004 |
| [ADR-132](0132-scripts-that-listen-and-stay.md) | Listening inside a script, saved scripts and modules | In development, SCRIPT-001 |
| [ADR-133](0133-send-a-change-to-other-versions.md) | A change in one version of a sound sent to the others | In development, VARIANT-004 |
| [ADR-134](0134-keep-the-audio-of-a-version.md) | The render of a version, kept to hear it without its plug-ins | In development, VARIANT-004 |
| [ADR-135](0135-variants-of-a-section.md) | Variants of a section: every track and the pattern row | In development, VARIANT-001 |
| [ADR-136](0136-the-versions-side-by-side.md) | A tray with a card for each version, and differences in words | In development, VARIANT-002 |
| [ADR-137](0137-combination-inside-versions.md) | Three-way combination compares and edits inside each version | In development, VARIANT-001 |
| [ADR-138](0138-moments-that-kj-keeps.md) | Moments that KJ keeps by itself, and which of them age thins out | In development, VARIANT-003 |
| [ADR-140](0140-key-and-scale-from-written-notes.md) | Key and scale from written notes | Proposed, #264, #226 |
| [ADR-150](0150-dependent-mix-scheduler.md) | Dependency-aware mix scheduler and opt-in live multicore playback | Proposed, ENGINE-001 phase 2 |
| [ADR-151](0151-extended-native-delay.md) | Extended native delay, schema 3 compatibility and shared modulated delay line | Proposed, implemented, MIX-014 (#333) |
| [ADR-152](0152-native-modulation-effect.md) | Native chorus/flanger modulation effect on the shared moving delay line | Proposed, implemented, MIX-015 (#334) |
| [ADR-156](0156-mono-loudness-and-loops.md) | Mono fold-down, loudness/peak targets with true-peak ceiling and seamless loop export in the shared render contract | Proposed, #338 step 2 (mono/targets and loops implemented; batch stage pending) |
| [ADR-157](0157-batch-asset-description.md) | One versioned JSON description for a batch of generated game assets | Proposed, #338 step 2, implementation follows |

Status shows the current standing; a record's own status line may be older. A record that is fully replaced moves to [the archive](../archive/README.md). ADR-009 is there, replaced by ADR-045. Where a later record supersedes part of one, the Status column names it.

Each record captures evidence, constraints, alternatives, consequences and reconsideration conditions. Acceptance here records a reversible engineering decision in scope. Owner approval is tracked separately for product and distribution decisions.
