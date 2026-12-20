# One session, three workspace presets

The [UX-001 implementation](../verification/windows-workspace.md) covers Production and Mixing. This page retains the original studies, including future features.

**Proposal for REQ-01/03/06.** The [workflow goal](../../PROJECT_VISION.md) is owner direction. The layouts, visual treatment, gestures beyond the [current map](interaction-model.md) and sequencing below await evaluation. [Audit](../archive/desktop-audit-2026-12-17.md) · [Tokens](workspace.md) · [Desktop contract](../specifications/15-user-interface.md)

Each numbered study uses synthetic content and illustrative readings. F marks future functionality throughout a labelled region including subordinate controls. The arrangements of existing actions are proposals too. No measured audio, vendor artwork or runtime controls are embedded.

## Production

![Three visible shared placements in the project context, step editing and a local Drone chord](production.svg)

1. Audition sampled percussion beside two synth destinations. Preserve search and scroll separately for Assets, Patterns and Instruments. An unavailable instrument offers information and local management. Never implicitly scan on selection.
2. Select Glass pulse at bar 9. Show four uses across the project even though only three are visible. Toggle simple steps by Space. A plus indicates complex material. Enter opens the same source with the local cursor. Show whether Play targets song or pattern and keep their positions distinct.
3. Edit the sustained chord against the drone, then return to the selected occurrence. For a variation, Make Unique first and confirm only that placement changes. Keep long texture clips visible above local velocity. Future inserts follow the destination even if a different placement uses it. At 1920 expand timeline and show the selected instrument alongside detail. At compact widths alternate Rack and Piano Roll while preserving both viewports.

## Recording and Mixing

![Snare Top with dry group and parallel send, compact mixer](mixing.svg)

[Wide 1920 × 1080 study](mixing-wide.svg) shows the rhythm section, doubled guitars and vocals together. In this 48-track metal session, bank by named groups or reveal the selected channel. Preserve the master and pin Drums and Crush where possible. A collapsed group keeps its name, child count and overload summary. Folder membership must remain distinct from audio destination.

1. Select Snare Top by name or keyboard, reveal its strip and highlight the matching header. Future capture needs input, armed and monitor state, latency-aware takes and linked edits across drum mics. Compare top/bottom polarity and timing before gain staging. Preserve offsets through trims. No waveform or capture support is implied by today's sample import.
2. Read the ordered inserts, including bypass and missing state. Follow output to Drums, then Master. Follow the separate post-fader send to Crush and its return. A send change leaves the main destination intact. Show the rejected edge and previous route on cycle failure. Future polarity, phase alignment and dynamics processors require their own operations.
3. Compare track, group and master peaks before and after the parallel return. Bank through bass, layered guitars and vocals without moving the selected channel. Return by breadcrumb. Require explicit metering points and overload holds before interpreting gain changes. Verify mute, solo and dry/wet relationships with audio, including tails.

## Mastering

![Stereo range, master chain, measurements and explicit full export scope](mastering.svg)

1. Zoom around the selection from 32 to 64 seconds. Show numerical endpoints and units. Future audio editing needs sample extent, snapping and zero-crossing inspection. Editing a range must never silently change file export scope.
2. Audition processed and level-matched reference at the same passage. Proposed reference monitoring bypasses the production output file. Pin source revision, range and processing state with each reading. Invalidate comparison when any changes. Verify reference exclusion by output hash.
3. Future integrated loudness, true peak, spectrum and dynamics require validated analysis and explicit windows. Keep existing sample peaks distinct. Confirm full stereo WAV destination, replacement and cancellation. Keep admitted revision visible during later edits. At wide widths expand the waveform and compare plots. At compact widths use tabs for chain, measurement and output with range always visible.

## Shared state and interaction

One Project and Session, one transport and one transaction history. Layout preferences store panes, split ratios, collapsed state and window bounds locally. Reset a preset without editing music. Keep typed track, time range, placement, lane, source, note selection and viewport anchors in the common workspace. Changing preset preserves the active playback target, playhead and undo depth. An optional agent indicator shows only relevant authorization or activity.

Before switching, resolve a gesture by explicit commit or cancellation. Reconcile IDs on each snapshot. A deleted target clears its detail and announces the loss. Never substitute the next row. Return focus to the same visible object or its pane launcher. Restore detached windows within visible monitor bounds. Native plugin windows follow their independent owner session. A preset switch cannot capture, reinstantiate or discard a pending editor. Surface pending conflicts before history, replacement or rendering.

## Size budget and QA-001

These are arithmetic studies of usable client pixels divided by scale, rounded down, before any additional OS chrome. Use measured client bounds at runtime. Top menu and transport cost 72 logical px, footer 32. Preserve 24 px minimum targets and scroll content. Never shrink a bitmap to simulate reflow.

| Client | Scale | Logical | Production | Mixing | Mastering |
| --- | --- | --- | --- | --- | --- |
| 1920 × 1080 | 100% | 1920 × 1080 | Rail, 16 steps, detail and editor | 16 lanes, 13 tracks + 3 pinned | Three panes and extended plots |
| 1280 × 800 | 100% | 1280 × 800 | 206 rail, 16 steps, 10 pitches | 9 lanes, 6 tracks + 3 pinned | Three panes under timeline |
| 1920 × 1080 | 150% | 1280 × 720 | Fold browser or tab detail | Remove 3 lanes before shortening mixer | Shorter timeline, keep output |
| 1280 × 800 | 150% | 853 × 533 | Overlay rail, page 8 steps | Toggle overview and mixer, master pinned | Range plus one tab |
| 1920 × 1080 | 200% | 960 × 540 | Tab detail, 8 steps plus scroll | One bank and master, chain flyout | Range plus one tab |
| 1280 × 800 | 200% | 640 × 400 | One editor, scroll pitches | Focus strip or chain with scroll | Range header and scrollable output |

Below 1000 logical px move secondary actions to a labelled menu. At 640 keep Play, Stop, clock, target and overflow within 600 px. With 296 px body reserve 28 for context and scroll the remaining 268. Keep focused fields, errors and Cancel reachable. Test actual minimum window constraints before promising support.

At every size and both themes, tab from transport through target to output, change a value without mouse, cancel a drag, undo once, switch preset and return. Check focus after collapse, long localized names, high contrast, screen-reader roles, mixed monitor moves and detached editor closure. Repeat with empty project and all three sessions. Record clipping, visible rows, lost selections, missed targets, timing and musician feedback separately. Static studies cannot pass this gate.

## Delivery through the [existing backlog](../roadmap/backlog.md)

1. **ROUTE-001 first, in a separate increment.** Deliver the selected strip, output picker, ordered insert list with bypass, one post-fader send, group level and meters together with real processing. Default Master. Use registered descriptors and stable slot and destination IDs. For a reorder, preview the insertion point, submit one checked command, restore prior order on failure. Expose identical discovery, query, preview, commit and undo to supported clients. Write the migration ADR and acceptance rows before changing format or API. No generic docking project.
2. Exercise one separately registered zero-latency effect on native and retained tracks feeding a group. Validate cycles and budgets off callback. Preserve unavailable bytes, editor conflict checks, independent render leases and direct format 1–7 hashes. Verify bypass, tails, failed publication, reopen, device restart and live versus candidate versus export. Follow [handoff](../agents/handoff.md). Pair QA-001 keyboard and scaling checks with this real workflow.
3. Extend the same presenter as operations arrive. External effects need separate admission, state and timing checks beyond PLUGIN-001. AUDIO-001/002 supply capture and nondestructive editing. AUTO-001 binds stable parameter identities. Analysis precedes mastering readouts. Introduce saved splits or detachment only after testing actual context switches. MUSIC-INTELLIGENCE remains independent.
