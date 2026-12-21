# Can a saved project reopen without its media or plugins?

- ID: storage
- Category: system
- Scope: Format, writer recovery and portable dependencies
- Reviewed: b1fec5aa0fd391a1db218a954412c4197c60a605
- Implementation: implemented
- Evidence: [Interrupted publication](../verification/windows-project-recovery.md) and [asset restoration](../verification/windows-audio-assets-sampler.md) cover controlled faults. [Routing checks](../verification/windows-routing.md) cover the serial subset. [Windows history and sampler checks](../verification/windows-musical-history.md) cover the independent client.
- Sources: [Storage](../../modules/persistence/project_storage.cpp), [records](../engineering/project-formats.md), [ADR-012](../decisions/0012-recoverable-project-publication.md)
- Related: [Model](model.md) · [Admission](instruments.md)
- Limits: Readable state and reproducible sound have different prerequisites.
- Open: How should future routing migrations preserve a missing insert and its order through bypass and reopen?
- Currency: current

## Explanation

Format 1 embeds clip notes. Later records separate sources, timing, devices and media. Format 7 adds multi-instrument patterns. Migrate earlier files by copy, reopen and compare IDs, sharing, allocator bounds and fixture sound. Format number alone cannot promise backward readability. [ADR-023](../decisions/0023-vst3-instrument-admission.md) permits larger opaque states and override counts than earlier format 7 readers.

Keep project, companion objects and recovery evidence distinct. The writer handle coordinates publication. Check the opened fingerprint, stage and revalidate bytes, then distinguish a ready candidate from the last published file. After interruption inspect both before choosing recovery. A leftover writer file alone says nothing about lock ownership. Follow the [state table](../engineering/project-recovery.md) before moving anything.

An [asset manifest](../engineering/audio-assets.md) identifies bytes and metadata. Move the matching .kj-assets sibling with the project, and .kj-history to keep its [checkpoints and variants](../decisions/0032-checkpoints-and-variants.md). Same-project save can preserve a missing object. A portable Save As needs verified objects. Restore by matching content. Device state instead travels as identity, parameters and opaque bytes. Preserve an unknown slot through save. Production requires its compatible admitted provider when used. A saved path never authorizes execution. Opening a project loads the discovered plug-ins it uses ([ADR-030](../decisions/0030-automatic-plugin-discovery.md)).

[Format 8](../engineering/project-formats.md) preserves group and slot IDs and ordered values even when the effect is absent. Earlier projects default to the direct path. Check [reader and writer](../../modules/persistence/persistence.cpp) before changing record order.

Format 9 adds optional lane records. Migrate earlier files by copy. See [track lanes](../decisions/0025-track-lanes.md) and [Windows checks](../verification/windows-workspace.md). Format 10 replaces the whole-file placement with audio regions and adds stateful insert records ([ADR-028](../decisions/0028-audio-regions-and-track-order.md), [ADR-029](../decisions/0029-processor-effects.md)).

Native WAV retains input bytes. Other supported formats are converted to float WAV for portable playback. Restore the exact managed bytes. See [audio assets](../engineering/audio-assets.md).

[Format 10](../decisions/0028-audio-regions-and-track-order.md) stores region identities and source ranges. [Processor inserts](../decisions/0029-processor-effects.md) retain state on tracks, groups and master. Channel zero addresses the master.

A checkpoint can preserve unsaved music without replacing the saved document. Removing an inactive line keeps its snapshots and audio. A [live switch](../decisions/0037-live-musical-history.md) checks both the protected state and target media before replacing working music. [Comparison](../decisions/0041-semantic-project-diff.md) and [combination](../decisions/0042-three-way-combination.md) only read history: a combination returns operations that the caller commits.
