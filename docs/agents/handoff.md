# Handoff

Preserve projects, archives and builds.

## In flight

- **PLUGIN-002** [ADR-049](../decisions/0049-vst3-process-isolation.md) proposed. [Tests](../verification/windows-vst3-isolation.md) cover crashes, hangs, checkpoints, audio continuity. Editors, WebView2 limits, physical input, mixed DPI, samplers over 768 MiB.

- **ANALYSIS-001** [ADR-040](../decisions/0040-listening-analysis.md) and track table ([ADR-056](../decisions/0056-track-table.md)): VERIFY.
- **ANALYSIS-002 and 003** [sample analysis](../decisions/0062-sample-analysis.md), [tempo and fit](../decisions/0063-confirmed-tempo-and-fit-advice.md): owner listening.
- **AUTO-002, MIDI-004** [ADR-058](../decisions/0058-instrument-automation-and-midi-controls.md) listening, MIDI files in live and MCP.
- **MIDI-IO-001** [output and clock](../verification/midi-output.md): Windows timing, hardware and listening. **UX-009** chords.
- **AGENT-002** project descriptions ([ADR-059](../decisions/0059-project-descriptions.md)).
- **CHOP-001** region pitch and stretch ([ADR-057](../decisions/0057-region-pitch-and-stretch.md)): listening, tempo-following lengths.
- **MIX-002** [serial compensation](../decisions/0031-serial-compensation-proposal.md) includes timing invalidation and cascaded tails. Check chains under load.
- **MIX-013** [phase](../decisions/0153-phase-analysis.md), [Align](../decisions/0154-align-a-track-in-time.md): [review](../verification/phase-analysis-review.md), owner check. **MIX-014** [Delay](../engineering/native-delay.md), **MIX-015** [Modulation](../engineering/native-modulation.md).

- **API-004-EXPORT, TIME-003** (#78, #82, #255): check dialogs, SECTIONS lane, [Render window](../decisions/0061-render-options.md), [separate tracks](../decisions/0074-separate-track-files.md), [FLAC/OGG/MP3](../decisions/0111-audio-export-formats.md) in independent players.
- **SCRIPT-001** [Lua](../specifications/12-scripting-runtime.md) (#133), [listening, saved scripts](../decisions/0132-scripts-that-listen-and-stay.md): agent use.
- **CHOP-002, AGENT-003** (#222, #223, #228, #243-#245): owner check, commercial editors.
- **LIBRARY-001** [sample library](../decisions/0115-sample-library.md) (#249): owner check.
- **UX-003** [audio-only tracks](../decisions/0048-audio-only-tracks.md).
- **ENGINE-002** [CPU load](../decisions/0103-cpu-load-of-devices.md) (#156): owner check.
- **ENGINE-001** [ADR-150](../decisions/0150-dependent-mix-scheduler.md): [follow-up](../verification/multicore-followup.md), owner.

- **AUDIO-005** [recording](../verification/recording.md) and **AUDIO-007** [punch, loop](../decisions/0117-punch-and-loop-recording.md) (#197): real interfaces. **AUDIO-010** [disk playback](../decisions/0130-playback-from-the-disk.md): long session.
- **AUDIO-006** [large sessions](../decisions/0090-one-copy-of-each-recording.md) (#230): real session.
- **ROUTE-004** [parent tracks](../decisions/0091-a-parent-track-carries-its-children.md) (#232), **MIX-010** [polarity](../decisions/0092-track-polarity.md), **MIX-012** [chain bypass](../decisions/0104-one-switch-for-a-whole-chain.md), **ROUTE-005** [relations](../decisions/0093-roles-and-relations.md) (#233): owner check.

## Next candidates

- **HEADLESS-001** #338 step 1: [verification](../verification/headless-package.md), owner listening.
- **HISTORY-006, VARIANT-002** [variants](../specifications/19-variants-and-history.md), [plan](https://github.com/gabrielezed/kj-daw/issues/286): [switch measured](../verification/song-switch.md), [in the session](../decisions/0120-song-switch-in-the-open-session.md).
- **MCP-001** [#56](https://github.com/gabrielezed/kj-daw/issues/56): agent task passed ([record](../verification/windows-mcp.md)). Next: consent, listening.
- **#151, #179** owner checks: [Solo](../decisions/0073-solo-is-for-listening.md), [Allow All in This Session](../decisions/0069-allow-all-in-this-session.md).
- **Fixed bugs** from #124 to #242, [#219](../decisions/0094-a-folder-for-each-new-project.md). Owner checks: alerts, tails, slices, plug-ins (#150), Alt+Tab.
- **#111** [readable values](../decisions/0078-readable-device-values.md), [presets](../decisions/0079-device-presets.md), [files](../decisions/0080-preset-files.md): vendors.
- **ROUTE-003** [several sends](../decisions/0076-several-sends-per-track.md) (#153): owner check, automation.
- **RENDER-001** [Render to Audio](../decisions/0075-render-to-audio.md) (#152) with VST3, **UX-008** Settings (#171, #128): owner checks.
- **MIX-005** [Limiter](../engineering/native-limiter.md) (#173): listening.
- **PERSIST-002** [autosave](../decisions/0081-autosave.md) (#196), **PERSIST-003** [older projects](../decisions/0086-saving-older-projects-in-place.md): owner check.
- **MIX-008** [Distortion](../engineering/native-distortion.md) (#192), **MIX-009** [Envelope](../engineering/native-envelope.md) (#209), **MIX-011** [IR Loader](../engineering/native-convolver.md) (#237), **INST-004** [Drum](../engineering/native-drum.md) (#210), [levels](../engineering/factory-levels.md), **#189** [loop tempo](../decisions/0087-pattern-loop-tempo.md): listening, CPU.

## Owner checks open

Listening: Sampler loops, crossfades, slices, VST3 effects, compensation. Workspace: DPI, keyboard, mouse. [Details](../verification/owner-acceptance.md).
