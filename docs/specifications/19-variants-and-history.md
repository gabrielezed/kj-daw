# Variants and history in the workspace

**Proposed contract for REQ-05.** The owner tried the [playable prototype](https://claude.ai/artifact/4RDi9rj9oHgGMWixg6C6WZ) and approved its direction on December 28, 2026. The switch works for the takes of audio items (VARIANT-002), and the Versions window changes song variant in the open session ([ADR-120](../decisions/0120-song-switch-in-the-open-session.md)). Tracks and parts keep variants of what they play, with the same switch, V, T and O (VARIANT-001, VARIANT-002). The rest has no code yet. Research and comparisons are in the [owner report](https://claude.ai/artifact/AQbiFCPKkDavWPacDRHQFP) (Italian). [ADR-118](../decisions/0118-variants-of-parts.md) records how variants are stored in the project, [ADR-119](../decisions/0119-compact-history.md) how the history is stored on disk. [Version history](08-version-control.md) stays the contract of what works today.

**Its one job:** a musician tries, hears, compares and keeps alternatives without learning a system. Success means that nobody needs the words branch, commit or merge.

## What exists and what is missing

| Exists | Missing |
| --- | --- |
| Up to 16 takes of an audio item, chosen with arrows on the item ([ADR-034](../decisions/0034-item-takes.md)), and variants of what a track plays, whole or in a range ([ADR-118](../decisions/0118-variants-of-parts.md)), of a whole section ([ADR-135](../decisions/0135-variants-of-a-section.md)), or how a channel sounds ([ADR-128](../decisions/0128-variants-of-the-sound.md)) | Alternatives of another length |
| Whole-project variants and checkpoints in a separate window ([ADR-032](../decisions/0032-checkpoints-and-variants.md)) | A switch where the music is. Today a name must be typed first |
| Opening a variant as a new session ([ADR-037](../decisions/0037-live-musical-history.md)) | A switch that keeps playback, undo and agent access |
| Comparison by entity and three-way combination ([ADR-041](../decisions/0041-semantic-project-diff.md), [ADR-042](../decisions/0042-three-way-combination.md), inside each version with [ADR-137](../decisions/0137-combination-inside-versions.md)) | A way to choose parts by ear |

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
- **A part carries what is played**: clips, audio items with their takes, and instrument automation in its range.
- **The sound of a channel is a part of its own.** For a track it holds the instrument, effects, sends, fader, pan, polarity, output and their automation over the whole song. For a group and the master it holds effects, fader and automation. Playing and sound are chosen independently: another take keeps the mix, another mix keeps the takes.
- **A mix variant** covers the sound of every channel, or of the chosen ones. See [mixing and mastering](#mixing-and-mastering).
- **Tempo, meter and sections**, and adding or removing tracks and groups, change only with a song variant.
- **Pattern placements** play several tracks, so they form a row of their own. Section and song variants include that row. A single track variant does not change them. A new variant plays its own copies of the patterns ([ADR-135](../decisions/0135-variants-of-a-section.md)). KJ should say so when the track sounds only through patterns.
- **A section marker is a shortcut to a range.** Moving or resizing it does not move variants. Its header shows the variants of the parts below it.

A variant of a part cannot change length in this version. A longer Drop is a song variant.

## Gestures

### The switch

`‹ name 2/3 ›` appears at the foot of a part, in a track header, in a section of the SECTIONS lane and beside the project name. In Mixing it appears on each channel strip for its sound, on the master, and once for the whole mix. It looks and works the same at each of them. The mix shows "Mixed" when its channels play different variants. Trying a new mix then first keeps what plays as a mix of its own.

- The arrows choose the previous or next variant. The name selects the place and opens the tray. In the mixer it opens a list.
- With one version there is only a small `+` on track, section and project headers, and none on parts. A musician who never uses variants sees nothing else.
- An audio item with several takes shows the same control for its takes in place of the Takes submenu. Delete Active Take, Crop to Active Take and Implode Items into Takes stay in the item menu.

### The tray

The tray opens below the arrangement for the selected place. It has one card for each version: name, color, small picture of the notes or waveform, who made it and when, and its difference from Original in words, such as "+6 notes, new sound". The lit LED marks the one that plays. Buttons change the scope from this part to the whole track or the section. Cards offer Compare, Rename and Put Away. This works ([ADR-136](../decisions/0136-the-versions-side-by-side.md)), except who made a version and when, which comes with the [History strip](#increments), and the song as a scope.

Put Away hides a variant and keeps it. Remove is only in the list of put away variants. It is one undo step.

### Keys, with the arrangement focused

In Mixing, the same keys work on the sound of the selected channel.

| Key | Action |
| --- | --- |
| V | Try a variant of the selection. The time selection comes first, then selected items, then the track |
| T, Shift+T | Next and previous version of the selected place. For an audio item with takes, next and previous take |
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

A strip lists moments, newest last, with the time and a label in words. The strip is not built yet. Selecting one shows and plays it, read only, with a visible banner. **Back to now** returns. **Continue from here** creates a song variant. The present stays on the variant that was left.

KJ keeps a moment by itself. This works ([ADR-138](../decisions/0138-moments-that-kj-keeps.md)):

- at each save, before a switch of song variant, and before the first change of an agent after access is granted;
- every ten minutes with changes, held in memory until a save or a switch, so that closing without a save leaves no trace;
- the music of an opened file, when the history does not hold it;
- never when the music equals the last moment.

Automatic moments thin out with age: all for a day, one an hour for a week, then one a day. Named moments and the newest moment of every variant always stay. Save Checkpoint becomes Name This Moment and keeps Ctrl+Alt+S.

The Versions window goes away when the strip and the tray do everything it does. A graph of variants stays a later, optional view (HISTORY-003).

### Agents

A variant made by an agent appears in the same places with the name of the client. The skill tells agents to try a variant before a creative change to existing material. Nothing in the interface requires an agent.

## Mixing and mastering

The same control serves an engineer who mixes a recorded band and never writes a note. Existing tools leave gaps: users report that Cubase snapshots do [not keep automation](https://forums.steinberg.net/t/save-automation-with-mixconsole-snapshots/688943), and mastering engineers save [a new project for each revision](https://forums.steinberg.net/t/keeping-track-of-multiple-revisions-on-a-mastering-project/114741) and keep settings in named files.

| Need | In KJ |
| --- | --- |
| "Louder vocals", a drier drum bus, another master | A variant of the vocal sound, of the drum group, of the master, or of the whole mix, with effects, plug-in settings and automation |
| "Go back to the mix of three weeks ago" | A named mix or a moment in History. Compare Parts takes only its drum bus |
| Another take after the mix is done | The take changes and the mix stays |
| Vocal Up, Instrumental, streaming and CD masters | Variants chosen together in the Render window, one file for each. This works ([ADR-131](../decisions/0131-versions-in-one-render.md)) |

**Listen side by side.** Live switching restarts plug-ins that differ, so it is not a fair test of two mixes. KJ renders both versions in the background, then switches between the renders instantly, at the same sample and without plug-in delay. **Level Match** is on by default: it measures integrated loudness and lowers the louder version, for listening only. A lamp shows it and the difference in LU is written beside it. After an edit the renders are marked as old, and Render Again makes them anew. A time selection limits both to that part. This works ([ADR-129](../decisions/0129-two-mixes-side-by-side.md)); the rest of this section is open where the [increments](#increments) say so.

**Send a change to other versions.** After a fix in the main mix, such as a removed resonance, the musician can apply that change to Vocal Up and the others. KJ lists the settings of the sound that differ, the last change first. A version whose value is one that the mix had before the change follows. A version with a value of its own is shown and keeps it, unless the musician lights it too. Working, from Send Changes in the menu of a variant ([ADR-133](../decisions/0133-send-a-change-to-other-versions.md)). Notes and items are not sent.

**Plug-ins.**

- Each version keeps the complete state of every plug-in, also settings that KJ cannot name. The difference shown in words uses readable parameters. For other changes it says "settings changed in the plug-in".
- Settings that differ need another running copy during a live switch. Each VST3 copy is a process, and [128 of them](../engineering/vst3-instruments.md) can exist at a time. A heavy mix cannot always run twice, so devices that are equal in both versions are shared, and side by side listening needs only one version at a time.
- **A kept mix must stay audible.** KJ refuses a VST3 build other than the one that made the settings, so an updated plug-in can silence an old mix. Keep Audio stores the render of a mix with it, to hear alone or beside the song as it plays now. This works ([ADR-134](../decisions/0134-keep-the-audio-of-a-version.md)). The musician chooses it, because a stereo mix of four minutes at 48 kHz and 24 bits takes about 69 MB before compression. Space Used lists it.
- A plug-in with random movement does not render the same twice. Side by side listening is then a comparison of two performances.

Recordings are never copied by a variant, so versions of a mix of large multitrack recordings cost only settings, plus the renders that the musician keeps.

## Song variants without a new session

The switch is a change inside the session, from the desktop and from live clients ([ADR-120](../decisions/0120-song-switch-in-the-open-session.md)). The second schedule below works ([ADR-122](../decisions/0122-a-version-takes-over-while-it-plays.md)), with limits for plug-ins ([ADR-123](../decisions/0123-plug-ins-keep-held-notes.md)). The complete contract:

- One transaction replaces the music with the other variant. Undo returns to the music and to the variant that was active.
- ID watermarks are shared by all variants of a project, so entities made in two variants never get the same ID.
- Playback keeps its musical position and the notes that are sounding, with a second schedule that is ready before the switch.
- Grants stay, because the document is the same one the musician approved. The base revision becomes stale, and the conflict says that the variant changed. This replaces a rule of ADR-037 and is history version 2 in discovery.
- Without a saved file there is no history store. Parts work, and song variants ask to save once.

## Public operations

All are registered, previewable and shared by desktop, CLI, live session and MCP. `variants.take-from-song` and `variants.apply-change` are proposals.

| Operation | Effect |
| --- | --- |
| `variants.try` | Tracks, or all of them with the patterns, a range or the whole time line, and a name or an empty text for the next free one. Creates and selects a variant |
| `variants.select` | Variant for a scope. The scope may be smaller than the variant |
| `variants.rename`, `variants.set-colour`, `variants.put-away`, `variants.remove` | The variant itself. Removing the active one is refused |
| `variants.take-from-song` | Parts of a checkpoint or song variant into the current song |
| `variants.send-settings` | Named settings of the sound that plays now into a version of the same channel that waits |
| `variants.keep-audio`, `variants.forget-audio` | An audio asset as the sound of a version at a time, and its release |
| `variants.list`, `variants.parts` | Variants with their state and the number of parts; parts with their versions and the active one. Author, time and the difference from Original come with the tray |
| `variants.content` | Pages of the notes, items and automation in every version of a part, active or not |
| `variants.try-sound`, `variants.select-sound` | The same for the sound of channels, one or `all` |
| `variants.sounds`, `variants.sound-content`, `variants.sound-differences` | Channels with versions of their sound; the complete settings of each version, active or not; the settings that differ from what plays now |
| History `select` with the session kept, `moments` | Extend the present history methods |

A candidate render with `variants.select` in its batch lets an agent hear a version without choosing it. Holding O, side by side listening and playing a past moment are listening states, like Solo: they change no revision.

## Space

- One recording is stored once, whatever number of variants uses it. This works today.
- **File > Space Used** shows the song with its variants, the history, recordings that nothing uses and rendered previews.
- Clean Up lists the unused recordings with length and size, lets the musician listen to each and moves the chosen ones to the system trash. A recording counts as used while the song, a variant, a kept moment or a saved undo step refers to it.
- KJ never deletes a recording or a kept render by itself.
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
| 5 | VARIANT-001 and VARIANT-002 | Variants of tracks and parts, then of the sound of tracks, groups, master and mix, then of sections |
| 6 | VARIANT-004 | Side by side listening with Level Match, several versions in one render, Keep Audio, sending a change |
| 7 | VARIANT-003 | The History strip, automatic moments and Compare Parts |
| 8 | PERSIST-004 | Space Used and Clean Up |

**Measured first.** With native devices the switch itself leaves no gap, but notes that are already sounding fall silent until the next note when the tempo, the delay of an effect or the instrument differs ([record](../verification/song-switch.md)). A song switch therefore prepares the other version as a second schedule, starts it silently at the first note that still sounds, and changes over with a short crossfade. The cost with VST3 instruments, in time and memory, is still to be measured on Windows. A version whose plug-ins cannot catch up in time changes over at once and the LED shows it.

## Acceptance

**Automated.** Trying a variant renders identically with every native device. Select, undo and redo restore exact content, including opaque plug-in state. Side by side renders are aligned to the sample and within 0.1 LU. Every stored field of an inactive version can be read. Saved, reopened and migrated projects are equal. Two random series of choices that end in the same choices render the same music. A failure at any step leaves the project unchanged.

**With people.** Five musicians who know neither KJ nor git, without explanation:

| Task | Proposed goal |
| --- | --- |
| Make a second version of a chorus | 5 of 5, within 30 seconds |
| Say which version is playing | 5 of 5, without a click |
| Take the bass from one and the drums from the other | 4 of 5, within a minute |
| Return to ten minutes ago | 4 of 5 |
| Two of them mix a recorded band: make a second mix and say which one is better at equal loudness | Both |
| Explain how it works | Nobody needs a word from git |

## Open points

- **An effect that moves in one section only**, such as a filter opening in a Drop, belongs to the sound of the track and not to the variant of that section. This keeps mix and arrangement apart. Check it with musicians.
- **Hidden names** while listening side by side, so that a choice is not made by expectation.
- **Variants with another length**, patterns inside a single track variant, and a variant in one project taken into another.
- **Several people** working on copies of one project.
