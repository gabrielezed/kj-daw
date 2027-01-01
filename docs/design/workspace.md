# Desktop workspace study and design

**UX-001 implemented subset.** [Production and Mixing](../verification/windows-workspace.md) supersede earlier fixed dimensions. The studies below remain design context.

[Theme](../../modules/ui/theme/Theme.hpp) uses Segoe UI, flat surfaces, restrained borders, teal selection and playback, amber focus and playhead, coral mute and overload, amber solo and bypass, reduced disabled contrast and a tinted pending transport. Track ID colors connect headers, clip bands and strips. Warm group and teal master bands distinguish groups and master. Stereo readings use green, amber above −6 dB and red on overload. The displayed peak holds for 750 ms.

[Layout](../../modules/ui/workspace/Workspace.cpp) keeps the menu, project, preset tabs and transport persistent. Production uses a 248–420 px local browser and resizable lower panes. The [mixer](../../modules/ui/workspace/Mixer.hpp) sizes whole strips around a fixed inspector and keeps the groups in their own section beside a fixed master. The bank takes priority over an optional compact duplicate. Compare [FL Studio mixer ergonomics](https://www.image-line.com/fl-studio-learning/fl-studio-online-manual/html/mixer.htm) and [REAPER screensets](https://www.reaper.fm/videos.php) for navigation context.

**Historical design proposal.** This is a manual-based workflow study. For subsequent implementation and offscreen evidence see the [December audit](../archive/desktop-audit-2026-12-17.md). Owner visual acceptance remains open.

| Reference | Observed convention and inference for KJ |
| --- | --- |
| [FL Studio](https://www.image-line.com/fl-studio-learning-content/fl-studio-online-manual/html/basics_workflow.htm) | Playlist, Channel Rack and Piano roll have specialized roles and direct shortcuts. Keep pattern/step editing distinct from arrangement placement, with clear source and selected instance. |
| [Ableton Live](https://www.ableton.com/en/live-manual/12/arrangement-view/) | Arrangement uses a common ruler, track lanes and distinct time versus clip selection. Keep the global time frame visible when editing a selected clip. |
| [Bitwig](https://www.bitwig.com/userguide/latest/a_musical_swiss_army_knife/) | Arranger, inspector, detail and automation panels follow a contextual layout. Give the detail pane a stable place, with automation target and scope visible. |
| [Studio One Pro](https://pae-web.presonusmusic.com/downloads/products/pdf/QSG_Studio-One-Pro-7_EN.pdf) | The Song unifies arrangement and mixing, and keyboard maps are switchable. Keep mixing close to arrangement and allow actions to be remapped. |
| [Cubase](https://www.steinberg.help/r/cubase-pro/15.0/en/cubase_nuendo/topics/mixconsole/mixconsole_in_lower_zone_r.html) | The lower zone can host mixing within a project. Dock folding and resizing should preserve arrangement scale and selection. |
| [REAPER](https://dlz.reaper.fm/userguide/ReaperUserGuide744c.pdf) | Dockable editors and region render routing allow dense multitrack operations. Offer focused routing/inspection surfaces with explicit channel destination and clear panel ownership. |
| [Logic Pro](https://support.apple.com/en-mz/guide/logicpro/lgcpd9638760/mac) | Track headers correspond to mixer channels, with context editors and independent media files. Keep identity consistent across the arrangement, inspector and mixer. |

## Workspace and behavior

The bottom strip groups transport icons and position. Project actions stay above the arrangement. The central ruler aligns track headers, clips, grid and cursors. The lower editor follows selected clip, notes/audio or automation and maintains a named focus target. Browser and inspector can collapse. Mixer and device chains share track selection; detached plugin editors remain subordinate to their project. Version comparison is visible in the affected lane or editor. Agent status appears only where relevant to connection and authorization.

Define track selection, time range and object selections distinctly. Zoom about pointer or playhead with a reversible keyboard action; scroll axes independently. Resize split panes within minimum sizes. Drag previews preserve anchor, offset and snap state. Escape cancels. Keyboard navigation and context menus respect focus, offer the same mapped actions and never leave the editor focus behind a hidden dock. Render waveform peak pyramids and virtualized note/clip items instead of sampling full content while painting. Accessibility exposes names, units, selected state and equivalent focused operations.

## Design tokens

These are the opaque RGB values used by `palette(bool)` in [Theme](../../modules/ui/theme/Theme.hpp). Drawing code adds state-dependent transparency and blends; the values alone do not establish contrast compliance.

| Role | Light | Dark | Behavior |
| --- | --- | --- | --- |
| Backdrop | #D1D7DA | #101215 | Workspace canvas and readout backgrounds |
| Panel | #E6EBED | #202428 | Panels and headers |
| Well | #FAFCFC | #14171A | Fields, plots and recessed readouts |
| Alternate | #F1F4F5 | #181C20 | Alternating lanes and control panels |
| Line | #B1BFC5 | #41494E | Borders and dividers |
| Grid | #D5DFE2 | #2A3035 | Grid lines and ordinary button fill |
| Ink | #18272D | #EFF4F5 | Primary text and pointers |
| Muted | #435962 | #A6B2B8 | Secondary text and inactive details |
| Accent | #006F64 | #50E1C4 | Selection, playback and active controls |
| Focus | #905000 | #FFC362 | Focus, playhead, solo, bypass and warnings |
| Danger | #A52A37 | #FF746D | Mute, recording, errors and overload |
| Meter | #008556 | #50D790 | Signal/activity lamps and level indication |

Use a platform sans at 12–14 logical pixels, tabular figures for meters and time, and 4/8/12/16 spacing values. Start with a 40–44 px transport, 28–32 px controls, 24–28 px ruler and resizable track heights. Icons follow a consistent stroke and accessible labels. Highlight hovered controls through surface contrast, selected clips through fill and outline, and keyboard focus independently of hover. Track color accents identify groups without replacing labels. Clip title and body expose type, and waveforms render from real min/max data. Piano-roll notes have resize handles and velocity shading. Automation segments render actual interpolation and accessible handle/value pairs. Faders and knobs expose numeric units and fine adjustment. Meters have readable scale, peak hold and clip state derived from audio telemetry.

Review token contrast, widget density, high-DPI interactions and performance with synthetic sessions. Use isolated screenshot capture, compare at designated resolutions, test keyboard/focus and seek owner feedback. [Desktop acceptance](../specifications/15-user-interface.md)

## Desktop comparison and implementation

The official Bitwig Arranger image was used to compare track header width, transport grouping, divider placement and context pane proportion. KJ leaves the track headers compact and removes a side pane when there is no useful content to browse. The official FL Studio piano-roll screenshot shows distinct pitches, a time-aligned event editor and note-edge gestures. KJ keeps the velocity lane aligned, makes right-edge resize contextual and retains an inspector for exact values. The official Live Arrangement screenshot shows that short rows and restrained clip color can leave room to scan many tracks. KJ uses a light default, thin separators, a tint for each track and an independent selected outline. Cubase’s lower-zone documentation informs the editor split; the Studio One, REAPER and Logic manuals informed the workflow comparisons above.

The early Windows study recorded a 27 px menu, 52 px transport including inset, 26 px ruler, 44/48/72 px track lanes, adjustable editor height and 202 px hideable inspector. The theme centralizes colors, fonts and interactive state. The first rendering review prompted a visible BPM label, repaired dark-field contrast, plain labels where platform text encoding mangled notation, a fitted audition fixture, thinner rows at 1280 × 800 and a visible horizontal navigation affordance. [Actual interaction map](interaction-model.md) · [Capture and status](../verification/windows-desktop.md)

## December component specification · proposal

Apply the role table above to the [three studies](layouts.md). Keep the approved light option and equivalent dark semantics. The table above records the current implementation palette; the [archived audit](../archive/desktop-audit-2026-12-17.md) describes the earlier study. Evaluate both before choosing a default. Use Background for the canvas, Surface for controls and pane headers, secondary text for units, dividers for structure only. Reserve Accent for navigation and selection. Derive a quiet selection wash by mixing 16% accent over the canvas. Check text against the resulting surface. Use warning for pending, error for recording and overload with independent symbols. No gradients or card shadows.

| Component | Proposed metrics and behavior in logical pixels |
| --- | --- |
| Global bar | 28 menu + 44 transport. Stable Play/Pause and Stop, tabular musical and elapsed clocks, effective tempo and meter, snap, playback target, device and export. Keep Stop and active recording indication visible during overflow. |
| Type and icons | Platform sans 13 for content, 12 minimum for secondary scales, 14 semibold headings, 20 tabular main clock. Right-align decimals, keep unit labels stable. Draw original 16 icons with 1.5 strokes in 28 targets. Square pane edges, at most 2 radius on fields. Use 4 internal and 8 between groups, 12 or 16 pane insets. |
| Buttons and toggles | Default 28 high, compact 24 minimum. Hover changes surface, press adds inset line, latched state has a check or explicit word. Selection gets a solid leading stripe and outline. Keyboard focus adds an independent 2 px ring with contrasting gap. Disabled actions show a reason. Pending keeps last confirmed value plus clock and text. |
| Pan, gain, knobs | Use vertical faders for level and horizontal bipolar pan with center detent. Reserve knobs for compact continuous parameters. Show value and unit on focus. Arrows step by descriptor, Shift-drag for fine adjustment, Enter opens numeric input and confirms, Escape restores. Offer reset through menu where a default exists. One checked transaction per gesture. |
| Meter pair | Label tap and L/R. Show dBFS ticks at 0, −6, −12, −24 and −48 in expanded view, peak and units in compact view. Proposed 1 s peak hold, latched CLIP plus reset independent of mute. Distinguish no telemetry from silence. Expose a requested reading without announcing every refresh. |
| Channel and chain | 100 minimum strip width, 260 detail rail. Named group rail and destination text accompany track tint. Mute and Solo show M/S and pressed state, bypass shows crossed path and text, unavailable shows ! and retained slot, future record arm uses hollow circle, actual recording solid circle and REC. No fake levels for missing devices. |
| Timeline | 24 ruler, 34 working row, 24 collapsed row and 72 detail. Distinct beat and bar weights. Clip type, name, shared count and note silhouettes or actual peaks. Show a handle at the active edge. Use a capped playhead and patterned time range distinct from selected objects. |
| Menus and docks | Command names and shortcuts match main and context menus. Menu key or Shift+F10 opens at focus. Tooltips repeat full truncated names, scope and units on hover or focus. A 6 divider has an enlarged hit area and keyboard resize action. Close and detach restore a reachable focus target. |

Target 4.5:1 for normal text and 3:1 for meaningful control edges and focus against adjacent surfaces. Validate selected, muted and warning combinations on both themes. Support keyboard pane cycling, logical Tab order, arrow navigation within grids, accessible name, role, value, units and state for painted items. Expose offscreen selections through reveal actions. Preserve native editor keyboard ownership and provide a host return command outside vendor content. Run the [scaling and scenario matrix](layouts.md) before acceptance.
