# Desktop workspace study and design

**Documented design proposal.** This is a manual-based workflow study. Desktop interaction and visual acceptance have not run.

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

The top toolbar owns transport, position and project-level actions. The central ruler aligns track headers, clips, grid and cursors. The lower editor follows selected clip, notes/audio or automation and maintains a named focus target. Browser and inspector can collapse. Mixer and device chains share track selection; detached plugin editors remain subordinate to their project. Version comparison is visible in the affected lane or editor. Agent status appears only where relevant to connection and authorization.

Define track selection, time range and object selections distinctly. Zoom about pointer or playhead with a reversible keyboard action; scroll axes independently. Resize split panes within minimum sizes. Drag previews preserve anchor, offset and snap state. Escape cancels. Keyboard navigation and context menus respect focus, offer the same mapped actions and never leave the editor focus behind a hidden dock. Render waveform peak pyramids and virtualized note/clip items instead of sampling full content while painting. Accessibility exposes names, units, selected state and equivalent focused operations.

## Design tokens

| Role | Light | Dark | Behavior |
| --- | --- | --- | --- |
| Background / surface | #F4F5F7 / #FFFFFF | #171A1F / #232832 | Layer pane surfaces sparingly |
| Text / secondary | #222731 / #525D70 | #E9EDF5 / #ABB6C7 | Use contrast checks on populated fixtures |
| Dividers | #C4CBD5 | #465166 | One logical pixel for lane/pane separations |
| Accent and focus | #155CA5 | #8BC3FF | Use a visible two-pixel focus ring and separate selection fill |
| Warning / error | #884900 / #A0283C | #FFC178 / #FF8F9B | Pair color with status text or icon |
| Enabled / disabled | Role color | Role color | Disabled state uses contrast-preserving muted treatment and semantic accessibility state |

Use a platform sans at 12–14 logical pixels, tabular figures for meters and time, and 4/8/12/16 spacing values. Start with a 40–44 px transport, 28–32 px controls, 24–28 px ruler and resizable track heights. Icons follow a consistent stroke and accessible labels. Highlight hovered controls through surface contrast, selected clips through fill and outline, and keyboard focus independently of hover. Track color accents identify groups without replacing labels. Clip title and body expose type, and waveforms render from real min/max data. Piano-roll notes have resize handles and velocity shading. Automation segments render actual interpolation and accessible handle/value pairs. Faders and knobs expose numeric units and fine adjustment. Meters have readable scale, peak hold and clip state derived from audio telemetry.

Review token contrast, widget density, high-DPI interactions and performance with synthetic sessions. Use isolated screenshot capture, compare at designated resolutions, test keyboard/focus and seek owner feedback. [Desktop acceptance](../specifications/15-user-interface.md)
