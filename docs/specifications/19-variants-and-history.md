# Variants and history in the workspace

**Proposed contract for REQ-05.** The owner tried the [playable prototype](https://claude.ai/artifact/4RDi9rj9oHgGMWixg6C6WZ) and approved its direction on December 28, 2026. No code exists yet. Research and comparisons are in the [owner report](https://claude.ai/artifact/AQbiFCPKkDavWPacDRHQFP) (Italian). [ADR-118](../decisions/0118-variants-of-parts.md) records how variants are stored in the project, [ADR-119](../decisions/0119-compact-history.md) how the history is stored on disk. [Version history](08-version-control.md) stays the contract of what works today.

**Its one job:** a musician tries, hears, compares and keeps alternatives without learning a system. Success means that nobody needs the words branch, commit or merge.

## What exists and what is missing

| Exists | Missing |
| --- | --- |
| Up to 16 takes of an audio item, chosen by file name in a submenu ([ADR-034](../decisions/0034-item-takes.md)) | Alternatives of MIDI, of a track, of a section |
| Whole-project variants and checkpoints in a separate window ([ADR-032](../decisions/0032-checkpoints-and-variants.md)) | A switch where the music is. Today a name must be typed first |
| Opening a variant as a new session ([ADR-037](../decisions/0037-live-musical-history.md)) | A switch that keeps playback, undo and agent access |
| Comparison by entity and three-way combination ([ADR-041](../decisions/0041-semantic-project-diff.md), [ADR-042](../decisions/0042-three-way-combination.md)) | A way to choose parts by ear |

## Words

| In the interface | Meaning | In the API |
| --- | --- | --- |
| Variant | An alternative of a part, a track, a section or the song | `variants.*`, history variants |
| Original | What was there before the first variant | Variant 0 of a part, the variant `Main` of a song |
| Mix | The pieces of a track or section come from several variants | No variant is active for that scope |
| History, moment | A past state of the song | Checkpoint |
| Take | A recording pass of an audio item | `audio-regions.*-take` |

Interface text never says branch, commit, merge, checkout, head or conflict.

## Model

- **A part** is one track over a range of ticks. A track variant covers the whole time line, a section variant the same range on every track. The parts of a track never overlap.
- **A variant has one name and one color**, on every part that it covers. "Heavy" of the Drop is also "Heavy" on the bass of the Drop.
- **The last choice wins, part by part.** Choosing Heavy for the Drop and then Original for its bass changes only the bass. The Drop then shows Mix.
- **An item belongs to the part in which it starts.** Its notes and tail may sound past the end.
- **A new range that crosses an existing part divides that part** at the new edge, in every version it has.
- **A part carries** clips, audio items with their takes, and the automation points in its range.
- **The sound of a track** (instrument, effects, sends, fader, pan, polarity, output) is a part of its own. Only track and song variants change it. A section variant changes sound through automation.
- **Tempo, meter, sections, groups and the master** change only with a song variant.
- **Pattern placements** play several tracks, so they form a row of their own. Section and song variants include that row. A single track variant does not change them, and KJ says so when the track sounds only through patterns.
- **A section marker is a shortcut to a range.** Moving or resizing it does not move variants. Its header shows the variants of the parts below it.

A variant of a part cannot change length in this version. A longer Drop is a song variant.

## Gestures

### The switch

`‹ name 2/3 ›` appears at four places: above a part, in a track header, in a section of the SECTIONS lane and beside the project name. It looks and works the same at each of them.

- The arrows choose the previous or next variant. The name selects the place and opens the tray.
- With one version there is only a small `+` on track, section and project headers, and none on parts. A musician who never uses variants sees nothing else.
- An audio item with several takes shows the same control for its takes in place of the Takes submenu. Delete Active Take, Crop to Active Take and Implode Items into Takes stay in the item menu.

### The tray

The tray opens below the arrangement for the selected place. It has one card for each version: name, color, small picture of the notes or waveform, who made it and when, and its difference from Original in words, such as "+6 notes, new sound". The lit LED marks the one that plays. Buttons change the scope from this part to the whole track, the section or the song. Cards offer Rename and Put Away.

Put Away hides a variant and keeps it. Remove is only in the list of put away variants. It is one undo step.

### Keys, with the arrangement focused

| Key | Action |
| --- | --- |
| V | Try a variant of the selection. The time selection comes first, then selected items, then the track |
| T, Shift+T | Next and previous version of the selected place. For an audio item with takes, next and previous take as today |
| O, held | Hear Original. Releasing returns. Nothing is saved |

V and O have no action in the arrangement today. Keys do nothing here while they play notes.

### Try a variant

1. KJ copies what plays now, moves the musician onto the copy and names it "Variant N". N is unique in the project.
2. The version left behind does not change again until it is chosen.
3. **Trying never changes the sound.** The render before and after is identical. When an item crosses the edge of the range, KJ cuts it so that notes and tails keep their full length.
4. A clip that shares its notes with clips outside the range stops sharing them in the copy. Original keeps the link.

### Hearing a change

- Default: at once, on the same musical position. An option waits for the next bar.
- When a version needs a plug-in that is not loaded yet, the current one keeps playing and the LED of the new one blinks until it is ready.
- Consecutive switches of one place form one undo step.

### Compare parts

On a song variant, Compare Parts lights only the parts that differ from the current song and gives each of them two buttons with the names of the songs. A row above the tracks lists differences outside parts: tempo, meter, sections, groups and master. A choice plays at once and is one undo step. When both songs changed a part since they separated, a mark says so. It asks for nothing more. Done leaves the choices in the current song.

### History

A strip lists moments, newest last, with the time and a label in words. Selecting one shows and plays it, read only, with a visible banner. **Back to now** returns. **Continue from here** creates a song variant. The present stays on the variant that was left.

KJ keeps a moment by itself:

- at each save, before a switch of song variant, and before the first change of an agent after access is granted;
- every ten minutes with changes, and on close;
- never when the music equals the last moment.

Automatic moments thin out with age: all for a day, one an hour for a week, then one a day. Named moments and the newest moment of every variant always stay. Save Checkpoint becomes Name This Moment and keeps Ctrl+Alt+S.

The Versions window goes away when the strip and the tray do everything it does. A graph of variants stays a later, optional view (HISTORY-003).

### Agents

A variant made by an agent appears in the same places with the name of the client. The skill tells agents to try a variant before a creative change to existing material. Nothing in the interface requires an agent.

## Song variants without a new session

Today a switch opens a new session: playback returns to zero, undo is empty and grants end. The switch becomes a change inside the session:

- One transaction replaces the music with the other variant. Undo returns to the music and to the variant that was active.
- ID watermarks are shared by all variants of a project, so entities made in two variants never get the same ID.
- Playback keeps its musical position and the notes that are sounding, with a second schedule that is ready before the switch.
- Grants stay, because the document is the same one the musician approved. The base revision becomes stale, and the conflict says that the variant changed. This replaces a rule of ADR-037 and needs a new history version in discovery.
- Without a saved file there is no history store. Parts work, and song variants ask to save once.

## Public operations

All are registered, previewable and shared by desktop, CLI, live session and MCP. Names are proposals until implementation.

| Operation | Effect |
| --- | --- |
| `variants.try` | Tracks or all, a range, a section name or the whole time line, optional name. Creates and selects a variant |
| `variants.select` | Variant for a scope. The scope may be smaller than the variant |
| `variants.rename`, `variants.set-colour`, `variants.put-away`, `variants.remove` | The variant itself. Removing the active one is refused |
| `variants.take-from-song` | Parts of a checkpoint or song variant into the current song |
| `variants.list`, `variants.parts` | Variants with scope, author, time, state and difference from Original; parts with their versions and the active one |
| `variants.content` | Pages of the notes, items, automation or sound of one version, active or not |
| History `select` with the session kept, `moments` | Extend the present history methods |

A candidate render with `variants.select` in its batch lets an agent hear a version without choosing it. Holding O and playing a past moment are listening states, like Solo: they change no revision.

## Space

- One recording is stored once, whatever number of variants uses it. This works today.
- **File > Space Used** shows the song with its variants, the history, recordings that nothing uses and rendered previews.
- Clean Up lists the unused recordings with length and size, lets the musician listen to each and moves the chosen ones to the system trash. A recording counts as used while the song, a variant, a kept moment or a saved undo step refers to it.
- KJ never deletes a recording by itself.
- Compressing unused recordings without loss is a later step. FLAC does not hold 32-bit float files.

## Limits

1,024 variants of parts in a project, 32 versions of one part, 64 song variants as today. Inactive content has its own bound of 100,000 entities. Limits are refused with the number reached, before anything changes.

## Increments

Each row is one or more pull requests. The first visible result needs no new model. The [plan](https://github.com/gabrielezed/kj-daw/issues/286) splits the rows into steps.

| Order | [Backlog](../roadmap/backlog.md) row | Result |
| --- | --- | --- |
| 1 | HISTORY-006, first step | The measurement below. Done for native devices |
| 2 | VARIANT-002, first step | The switch on the takes of an audio item |
| 3 | HISTORY-006 | A song switch that keeps playback, undo and access |
| 4 | HISTORY-005 | The compact history of ADR-119, with migration. Automatic moments need it |
| 5 | VARIANT-001 and VARIANT-002 | Variants of tracks and parts, then of sections, then of the sound |
| 6 | VARIANT-003 | The History strip, automatic moments and Compare Parts |
| 7 | PERSIST-004 | Space Used and Clean Up |

**Measured first.** With native devices the switch itself leaves no gap, but notes that are already sounding fall silent until the next note when the tempo, the delay of an effect or the instrument differs ([record](../verification/song-switch.md)). A song switch therefore prepares the other version as a second schedule, starts it silently at the first note that still sounds, and changes over with a short crossfade. The cost with VST3 instruments, in time and memory, is still to be measured on Windows. A version whose plug-ins cannot catch up in time changes over at once and the LED shows it.

## Acceptance

**Automated.** Trying a variant renders identically with every native device. Select, undo and redo restore exact content. Every stored field of an inactive version can be read. Saved, reopened and migrated projects are equal. Two random series of choices that end in the same choices render the same music. A failure at any step leaves the project unchanged.

**With people.** Five musicians who know neither KJ nor git, without explanation:

| Task | Proposed goal |
| --- | --- |
| Make a second version of a chorus | 5 of 5, within 30 seconds |
| Say which version is playing | 5 of 5, without a click |
| Take the bass from one and the drums from the other | 4 of 5, within a minute |
| Return to ten minutes ago | 4 of 5 |
| Explain how it works | Nobody needs a word from git |

## Open points

- **Equal loudness while comparing.** A louder version tends to win. A switch in the tray should match levels for listening only. It needs a loudness measurement of both versions, and is not part of these increments.
- **Variants with another length**, patterns inside a single track variant, and a variant in one project taken into another.
- **Several people** working on copies of one project.
