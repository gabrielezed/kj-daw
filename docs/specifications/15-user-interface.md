# Desktop interaction

**Implemented Windows MIDI slice.** The desktop connects a native window, transport, arrangement, resizable piano roll, velocity lane, inspector and file lifecycle to the shared session. See the [interaction inventory](../design/interaction-model.md) and [Windows verification](../verification/windows-desktop.md) for behavior and evidence.

**Approved direction and proposed full interface contract for REQ-01 and REQ-03.** Show global menu, persistent transport with beat/time, tempo and meter once backed by live state, track headers alongside a shared timeline, and a context editor beneath. The browser and inspector are collapsible. Mixer and device chains have dedicated reachable views. Audio editor, piano roll, step sequencer and automation operate on the selected object. Version history, agent status and optional collapsible agent panel use normal workspace affordances.

Project state comes from snapshots. Selection, scroll, layout and editing mode stay workspace-local. A gesture uses a transient preview and submits one typed transaction at completion. Escape cancels. Keyboard navigation, focus restoration, selection, zoom, drag/drop, pointer capture and context menus share documented affordances. When the base changes during a gesture, preserve stable context and show the conflict or revalidate explicitly. Ship controls after their operations exist and support the same semantic API.

Accept isolated screenshots at 1,280 × 800 and 1,920 × 1,080, testing 100%, 150% and 200% scaling. Inspect overflow, focus, selection, contrast, screen-reader labels and keyboard-only editing. Exercise a clip edit, save/reopen and independent audio playback. Record owner usability feedback separately. [Workflow and design tokens](../design/workspace.md)
