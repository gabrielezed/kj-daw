# ADR-025 · Nested tracks and whole-file audio

UX-001 owner direction calls for ordinary tracks with children and direct WAV drops. A sampler note would impose pitch, note duration and instrument replacement. Instead one track can own both its instrument and one whole-file region. No provider type enters the model. AUDIO-001 recording and AUDIO-002 source editing remain separate.

Format 9 adds one optional lane record per track. Parent IDs form contiguous preorder, with at most eight levels including roots. Insert the newest child immediately after the parent. Reject removal that would orphan children. Nesting organizes the arrangement. [ADR-091](0091-a-parent-track-carries-its-children.md) also makes it a signal path. Formats 1–8 migrate by copy with empty references.

The region references one manifest entry with an absolute musical start. Derive duration from decoded frame count at the original rate. Changing tempo moves the start in seconds without stretching the file. The prepared production graph holds immutable media and integer frame bounds. Linear interpolation addresses each source frame independently of callback block size. Add mono equally to both channels or retain stereo before the existing inserts, balance, gain and sends. Exclude arrangement media from isolated pattern preview and legacy MIDI reference rendering. Limit to 64 regions in a project. Revisit this bound with streaming and a dedicated region collection before supporting long stems, trimming or multiple regions per track.

Use the additive API 1 routing profile. The desktop decodes authorized paths off-thread and previews allocated IDs before one revision-checked commit. Remote clients can reference existing assets only. Preserve generation checks and reject the entire batch on a conflict.
