# Desktop architecture and playback foundation

## Desktop composition

`apps/desktop/main.cpp` owns the native JUCE window, process mode and preferences. Workspace owns layout, file dialogs, common actions, export jobs and a single session controller. Arrangement and PianoRoll paint viewport data and keep transient gestures. Inspector edits through the same command variants. Selection uses typed IDs and gets reconciled against each immutable snapshot. Model, commands, persistence and offline audio do not link JUCE.

The session controller stores a saved snapshot and compares musical content to report dirty state. The allocator watermark still follows the saved document format and survives undo. Project changes replace the session and clear workspace selection. Unsaved changes offer Save, Discard and Cancel. WAV export snapshots the current project, renders on a joined worker and reports completion on the message thread. The desktop streams [production stereo PCM16](production-export.md) at 48 kHz with independent budgets. [Reference mono](render-analysis.md) remains a separate profile.

The Windows Session menu enables an optional [local access gateway](live-protocol.md). The message thread dispatches external edits through the same workspace and publication path as editor actions.

Timeline mapping is common to ruler, painted data, scrolling and hit tests. Arrangement only paints visible track rows and horizontal intersections. Note and velocity data use one painted surface; there are no per-note widgets or subdivisions. Piano roll scans the selected clip per paint, so larger single-clip density and repaint profiling remain follow-up gates. Pattern and asset browsers and the mixer share workspace context. See the [audit](../archive/desktop-audit-2026-12-17.md).

## Live playback

The workspace and Windows live gateway share [one runtime controller](live-transport.md). Its atomic transport word binds the position update to a control generation so an old callback cannot undo a seek or stop. Plan publication and reclamation remain on the control thread.

The [production path](native-production.md) prepares immutable schedules and mix settings. Retained instances follow [owner-affine preparation and retirement](processor-lifecycle.md). Publication protects callback reads with a hazard pointer. A control-side owner reclaims withdrawn plans after use. A scalar mix change can share the schedule.

Arrangement playback and [pattern looping](channel-rack.md) can include admitted [Windows instruments](vst3-instruments.md). Live preview and committed revision can differ during a gesture. A verified single checkpoint may retain the schedule under [ADR-023](../decisions/0023-vst3-instrument-admission.md). Recording and general latency compensation remain outside this slice. Keep KJ callback work bounded, with no file I/O, Session locks, allocations or resource destruction. Deadline profiling remains separate.

Audio opens on first Play or when the Audio section of Settings opens. JUCE owns the selected audio system (WASAPI modes, DirectSound or ASIO on Windows; ALSA or JACK on Linux), output endpoint, channel grouping, rate and buffer ([ADR-033](../decisions/0033-audio-device-systems.md)). The choice is saved in the application settings and restored when audio first opens; drivers with a control panel expose it there. Switching device stops playback; the device-rate lifecycle callback invalidates the usable sample rate and the control thread prepares the matching plan. A failed initialization reports a status and leaves project editing available. Core playback tests verify sample alignment and seek. The optional silent hardware smoke renders inside the actual callback, observes signal before clearing output, and checks seek/pause/stop and a tempo-plan replacement without audible playback. Settings > Audio holds the off-by-default **Play the mix on several cores** switch; enabling it rebuilds the live plan with per-worker scratch, keeps the fixed pool until audio shutdown, and passes the pool to arrangement playback under the callback's block deadline ([ADR-150](../decisions/0150-dependent-mix-scheduler.md)).
