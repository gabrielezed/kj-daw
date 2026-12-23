# ADR-052 Named sections and markers

Status: proposed, implemented (issue [#82](https://github.com/gabrielezed/kj-daw/issues/82), TIME-003).

## Context

Musicians and agents talk about "the intro" or "Drop A", while renders and analyses needed ticks. The project had no place for section names, so every client kept its own table.

## Decision

A project holds up to 1,024 markers. A marker has an ID, a name, a start tick and a length. Length 0 is a point, any other length is a section. One entity covers both, so an edit can turn one into the other.

- IDs come from the shared document namespace and appear in `created`.
- Markers are stored by start, then ID. They may overlap and may lie past the last clip, so a form can be planned first.
- Tempo and meter edits do not move them: like clips they are anchored to ticks.
- Names are not unique. A song may have two verses, and a uniqueness rule would make renames order-dependent.

**Operations.** `markers.add`, `markers.rename`, `markers.move`, `markers.resize` and `markers.remove`, in the routing discovery profile. `markers.list` pages them, also for a checkpoint. Diff and three-way combination treat them as entities.

**Ranges by name.** `render.submit`, `analysis.submit` and `export.wav` accept `section "name"`, and `kj-headless render` and `analyze` accept `--section NAME`. The exact name must match one section: an unknown name is `missing`, a repeated name or a point marker is `invalid`. The end is cut at the end of the arrangement, because a last section often reaches the end of its bar. The name is resolved in the project that is rendered, so a candidate that moves the section renders it at its new place. `analysis.submit` measures the section inside an existing render. Listening analyzers still measure whole renders, so render the section for them. A headless comparison uses the section of the same name in each project.

**Format 18** adds `marker ID "NAME" START LENGTH` records after the meter records. Formats 1 to 17 load without markers.

**Desktop.** A SECTIONS lane appears above the tracks with the first marker. A click selects the section's time range and moves the play cursor, a drag moves it, its right edge resizes it, and a double-click or right-click edits it. View > Add section (Alt+K) covers the time selection or the bar at the play cursor.

## Not included

The persistent loop range, markers in Standard MIDI Files ([ADR-050](0050-standard-midi-files.md)) and a report by track and section (#79).
