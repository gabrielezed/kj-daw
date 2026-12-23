# ADR-056 | Tracks by sections in one measurement

Status: accepted. The owner chose "table and whole songs" for [#79](https://github.com/gabrielezed/kj-daw/issues/79) and [#43](https://github.com/gabrielezed/kj-daw/issues/43) on December 23, 2026.

**Context.** To compare the parts of a song an agent had to render each window, analyze it with at most eight stems and repeat for the next window. Every stem was a separate render, live renders stop at 120 seconds, and the agent joined the results itself.

**Decision.**

- One analysis job renders the production mix once and streams it. While it renders, the worker reads each channel and group after its inserts, fader and pan and feeds one accumulator per row. The analyzers catch up about once a second on up to half the processor's threads, because they cost far more than the render. No PCM is kept beyond that second, so the job only follows the two-hour export limit.
- The job starts from a project revision, not from a render. Its live method is `analysis.tracks`, next to `analysis.submit`, and it needs both `audio.analyze` and `audio.render`. Its status, result, cancel and release are the existing analysis ones.
- Sections are the named sections ([ADR-052](0052-named-sections.md)), or runs of bars.
- Columns name their measure and unit once and each row lists values in that order, which keeps a 20-track song within the response limit. Analyzers stay generic: columns come from the measures they declare.
- `peak`, `level` and `contribution` are measured from floating-point samples, so a channel above full scale before the master is reported as such. Analyzers read PCM16 and see it clamped.

**Alternatives.** Soloing each track, as stems do, costs one render per track and changes what a compressor on a group does. Keeping a retained render as the source would keep the 120-second limit.

**Consequences.** A row before its group or master is not what a solo would sound like, because later processors act on the sum. Stems and `analysis.submit` stay for that and for comparing two renders. A five-minute song with 20 tracks took 38 seconds in a release build on a four-core Linux container, and its JSON was 72 KB. Limits are 64 rows besides the mix, 128 sections and 2,048 cells, and a table occupies the single audio worker while it runs.

**Reconsider** when a table of a normal song takes longer than an agent will wait, or when the desktop shows one.
