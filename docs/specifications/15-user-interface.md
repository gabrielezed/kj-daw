# Desktop interaction

**Implemented Windows MIDI slice.** The desktop connects a native window, transport, arrangement, resizable piano roll, velocity lane, inspector and file lifecycle to the shared session. See the [interaction inventory](../design/interaction-model.md) and [Windows verification](../verification/windows-midi.md) for behavior and evidence.

The arrangement has collapsible conductor lanes for tempo and meter with exact transactional editors and keyboard access. Its bars and beat grid follow the project meter. The transport displays elapsed time and active signature and shows one BPM value editable by double-click at the active tempo point. The [timing walkthrough](../engineering/timing-maps.md#desktop-walkthrough) describes the edit scope and source-local piano-roll grid.

The selected track opens an on-demand instrument editor. An admitted external instrument can open its original editor before MIDI content exists. See the [Windows VST3 workflow](../engineering/vst3-instruments.md). The Mixer command opens a collapsible horizontal track strip area and master strip. Gain and pan display editable values, meter levels come from the live signal path, and mouse gestures commit one transaction on release. The arrangement, pattern library and piano roll remain available. [Instrument and mixer walkthrough](../engineering/native-production.md#desktop-walkthrough)

**Approved direction and proposed full interface contract for REQ-01 and REQ-03.** Show global menu, persistent transport with beat/time, tempo and meter once backed by live state, track headers alongside a shared timeline, and a context editor beneath. The browser and inspector are collapsible. Mixer and device chains have dedicated reachable views. Audio editor, piano roll, step sequencer and automation operate on the selected object. Version history, agent status and optional collapsible agent panel use normal workspace affordances.

Project state comes from snapshots. Selection, scroll, layout and editing mode stay workspace-local. A gesture uses a transient preview and submits one typed transaction at completion. Escape cancels a preview or clears the piano-roll selection. Group motion preserves microtiming; Q explicitly quantizes selected starts. Modifier-click can cycle stacked notes. Keyboard navigation, focus restoration, selection, zoom, drag/drop, pointer capture and context menus share documented affordances. When the base changes during a gesture, preserve stable context and show the conflict or revalidate explicitly. Ship controls after their operations exist and support the same semantic API.

Accept isolated screenshots at 1,280 × 800 and 1,920 × 1,080, testing 100%, 150% and 200% scaling. Inspect overflow, focus, selection, contrast, screen-reader labels and keyboard-only editing. Exercise a clip edit, save/reopen and independent audio playback. Record owner usability feedback separately. [Workflow and design tokens](../design/workspace.md)

File > Render opens the render window: range, format, tail and file panels, the expected length and size, a warning for muted and soloed tracks, and the measurements of the result. It asks before replacing a file unless the musician chose otherwise. A non-modal progress row reads from the active export worker and provides a keyboard-reachable Cancel button. Workspace edits and transport remain available during rendering. [Desktop export contract](../engineering/production-export.md)

## Settings

Edit > Settings (Ctrl+,) opens one window for the preferences of this computer. They are never stored in a project and have no undo. Sections are listed on the left. The search lists single settings by name, and Enter opens the section and focuses the control. **Restore Defaults** changes only the open section.

| Section | Settings |
| --- | --- |
| Audio | System, device, channels, rate and buffer, also from Audio > Audio Settings. Choices wait for Apply, because opening a device stops playback. If the device does not open, KJ returns to the previous one and shows the reason. The defaults follow the system's default device. |
| Plug-ins | Folders searched for VST3 plug-ins, with their state, rescan and scan report, also from Track > Plug-ins. It has no defaults to restore. |
| Appearance | Theme and workspace layout. Its defaults are the dark theme and the panels of the first start. |
| Editing | Snap, typing keyboard and previews that follow automation. |
| Saving | Autosave interval, or off. |

Other settings apply at once. The menus and the toolbar stay, and the window reads the same values from their owner, so the two cannot differ. A damaged value in the settings file gives its default and leaves the others alone. A section appears only when its settings work. Agents have no access to these settings. A new section derives from `SettingsSection` in `modules/ui/workspace/SettingsPanel.hpp`.

## Live request notifications

On Windows, Session > System Notifications is checked by default and remembered per user. When KJ is minimised or another application is in front, a new connection, audio import, Save As or export request triggers one notification. A request first seen in the foreground notifies if KJ goes to the background before the answer. Changing focus never repeats it. The Session menu shows what Windows did with the last one: accepted, held back with the reason Windows reports, or refused. Turning the switch off withdraws current notifications.

Clicking restores KJ and opens or focuses the matching review dialog. A late click, or one while a project is opening, only restores KJ. Only the dialog can grant access or approve files. The footer, Session menu and automatic import prompt remain available when notifications are disabled, suppressed or unavailable. See the [live protocol](../engineering/live-protocol.md).

## Serial mixer

Ctrl+M docks the mixer below the browser, arrangement and editors at full window width, as in a console dock. Drag its splitter to resize it. The Mixing tab and View > Mixer (full view) dedicate the body to the mixer, and Ctrl+M closes it from there. Choose a track strip or select a group in the signal path selector. The selected group stays pinned alongside Master while tracks scroll. The ordered list shows ordinal and bypass state for each slot. Up and Down move the selected slot in one transaction. The SENDS list holds up to eight sends, each with a switch, a group, PRE, a level knob and Remove; **+ Send** offers the groups that the track does not feed yet. Track strips show the same switches and knobs, on lines that all strips share so that the faders stay level. A strip without room for all of them counts the rest. Escape cancels an active insert or send drag. Keyboard focus, device scaling and owner acceptance remain separate [verification gates](../verification/windows-routing.md).

Group gain and ordered insert edits participate in unsaved state. Closing a changed project requires the same save decision as a track edit. Returning to the saved content through history clears the warning.

## UX-001 workspace contract

Production and Mixing switch locally by tab. Retain the same Project, Session, transport, selection, history, editor host and pending operations. Keep project identity, playback target, time, tempo, meter and snap visible. Store presentation preferences separately. Retain the light default.

Use one collapsible browser for Patterns, Assets and Instruments. Only allocate the Piano Roll when a source is available and the editor is enabled. Keep Rack and note zoom independent of arrangement navigation. Mixing dedicates the body to routing and a scrollable bank with pinned group and master. Display peaks only from telemetry. See [interaction map](../design/interaction-model.md) and [verification](../verification/windows-workspace.md).

Use one track type. The track column accepts double-click for inline naming and Shift-double-click for a child. Enter confirms and Escape cancels. Dropping supported audio files creates named tracks as one undoable edit. Keep the movable, resizable Channel Rack inside the workspace and the play/pause and stop icons on the bottom strip. See [gestures](../design/interaction-model.md).

## UX-002 editing, effects and layouts

The top bar Layout selector and View > Workspace Layout apply a preset without changing the project. Producer shows Patterns, the Channel Rack and the Piano Roll with the mixer undocked. Sound Engineer shows Assets, the arrangement and a docked mixer at least two fifths of the window high. Users can still open, close and resize every panel afterwards. Dock state, height and the last preset are stored as presentation preferences.

Each track header and mixer strip has an FX button. It is highlighted while active inserts exist, and the strip shows active over total slots. It opens the FX chain window for that track or group: Add FX lists built-in effects, then every discovered plug-in effect, which loads when chosen, and Rescan plug-ins; Remove, Up, Down, Bypass and Edit act on the selected slot; Delete, Up/Down and Enter work from the keyboard and double-click opens a plug-in editor. Built-in effects show their scalar control in the window.

Drag a track header between tracks to reorder it with its children, or onto a track to nest it. A nested track plays through its parent. The output menu of the signal path offers the parent, the groups and the master. S splits the selected clips and audio regions at the playhead, also from Edit > Split. Audio regions can be dragged, moved to another track, trimmed from either edge and deleted. Waveforms show peak and RMS per channel and individual samples at high zoom. Ctrl+wheel zooms the arrangement from 0.02 to 40,000 pixels per beat around the yellow play cursor, which keeps its position on screen; a cursor outside the view is centred first. The zoom buttons and View > Zoom behave the same, and the piano roll zooms around the cursor it draws. New Project asks to save unsaved changes, like Close.

A plain click in the lanes, on a clip or on a region places the play cursor there, snapped unless Alt is held; playback continues from it. Right-click the ruler to insert, edit or remove a tempo or time signature change at that position. Changes after the start are flagged in the ruler and double-click edits them. The tempo and meter lanes remain under View > Tempo and Meter Lanes, and the Conductor button is gone. The transport has Go to start and Go to end buttons, also Home and End.

The mixer bank starts with the Master strip, which has its own FX chain. Track strips show pan as a knob reading C, L n or R n; double-click centres it. Faders, pan knobs, send levels and the gain of an audio item in Item Properties are heard while they are dragged and commit one transaction on release; Escape cancels the drag. Volume automation is a stage in series before the fader, on tracks, groups and the master. An A light marks an automated channel and opens its lanes; an arrow beside the fader shows the volume lane at the playhead. Note and sample previews play through the master fader and, with Edit > Previews Follow Automation (off by default, a workspace preference), through the volume automation of their track, its group and the master at the playhead. An open plug-in editor receives the live input of its slot, so its meters follow playback.

KJ keeps one entry on the taskbar and in Alt+Tab, like REAPER. FX chains, plug-in editors, Render and Settings float over the main window: they stay above it, minimise with it and have no taskbar or Alt+Tab entry. Original plug-in windows follow the main window independently. An unresponsive window can remain visible until explicitly discarded. The instrument panel and FX row each show an editor LED separate from audio Restart. Click it to focus, reopen after failure or confirm discard when unresponsive. Alerts and dialogs remain attached, and menus and pop-ups are temporary. The Channel Rack stays inside the workspace.

Plug-ins need no approval ([ADR-030](../decisions/0030-automatic-plugin-discovery.md)). KJ scans for them at startup and lists them in Add FX, Track Instrument and the Channel Rack; a plug-in loads when first chosen or when an opened project uses it. Track > Plug-ins offers Plug-in Folders, Rescan Plug-ins and Scan Report. Plug-in Folders lists the standard locations and the added folders, each with a lamp, its plug-in count or its problem. Added folders can be changed and removed. Progress and results appear in the status bar.

A borderless splash opens first, centered on the display, with the KJ mark, the version, the current step and an LED progress row. It has no minimum time. It closes when the main window can be used, or earlier when KJ has to ask about recovery or read-only access or report an error. Child processes, scans, verification modes and `--build-info` never show it. Reading a project and starting its plug-ins run on workers. File > Open shows the same steps in a modal panel over the workspace. Until the project is ready, editing, playback and live requests wait. A plug-in that a later scan finds loads in the background. The status bar names plug-ins that failed, and the tracks and channels whose plug-ins were not found.

After a KJ that ended without closing its project, the next start lists the unsaved work, newest first, with name, time, age and file ([ADR-081](../decisions/0081-autosave.md)). The list floats over the usable window and waits for other questions. **Open** makes the work unsaved changes of its file, **Save as New File** leaves the open project alone, **Delete Copy** asks first, and **Later** or Escape decides nothing. File > Recover Unsaved Work opens the same list.
