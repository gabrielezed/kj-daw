# Verification records

[Windows MIDI input](windows-midi-input.md) gives the owner checks and measurement protocol.
[Song switch while playing](song-switch.md) measures what is lost when the song changes to another version.
[Recording](recording.md) covers alignment, long takes, monitoring and the check with a cable.

[Windows VST3 isolation](windows-vst3-isolation.md) compares synchronous and pipelined fixture processing and documents the fault protocol tests.

[Windows musical history](windows-musical-history.md) covers API-008, the #35 sampler and item regression, and independent MCP verification.

[MIX-002 Windows foundation](windows-mix-foundation.md) records master save protection, isolated scanner checks and render comparisons. [MIX-002 compensation](mix-002-compensation.md) records phase 1 plug-in delay compensation, seek reset and the manual Windows checks. [Multicore scheduler](multicore-scheduler.md) records the ready-node pool, parity and offline speed measurements of ENGINE-001 stage 2. [Live multicore](multicore-live.md) records the opt-in live callback scheduler, deadline fallback, status counters, desktop lifecycle checks and silent-device measurements of stage 4. [Multicore follow-up](multicore-followup.md) records the deadline ABA fix, TSan CI, export pool, work threshold, realistic 48 kHz measurements and live checks.

[Windows baseline](windows-baseline.md) records the first host verification and evidence boundaries. [Test tiers](../agents/testing.md) explain what each result covers.

Use `tools/build-evidence.ps1` from a known checkout to record the configuration, source revision, working-tree state and artifact hashes. Keep compiler, relevant flags, build/test commands and logs alongside the record. A source change after compilation invalidates a claim that the artifact was built from the changed code. For a test-run report, record each status as PASS, FAIL, NOT RUN or BLOCKED.

Run `benchmarks/reference-render.ps1` against a known CLI to sample wall-clock process startup, project load, offline render and WAV file publication. Capture cold/steady runs and machine load separately when comparing changes. The benchmark does not measure callback deadlines, device latency or multicore throughput.

[Windows desktop baseline](windows-desktop.md) records synthetic editing, the live callback smoke and actual workspace captures separately. [Windows MIDI maturation](windows-midi.md) adds command parity, the dedicated Win32 input harness and artifact provenance.

[Windows live session](windows-live-session.md) records external process access, shared desktop state, authorization and playback.

[Windows MCP verification](windows-mcp.md) records independent protocol clients, desktop integration and the separate Codex workflow. Records dated before 21 December 2026 ran the removed Python adapter with `PYTHONPATH`. To repeat their MCP steps on a current checkout, use `tools/test-mcp.ps1` with a built `kj-mcp.exe`.

[Windows live transport verification](windows-transport.md) records shared control, hardware observations and persistent-state invariants.

[Windows render and analysis verification](windows-render-analysis.md) records numerical signal tests and the independent feedback workflow.

[Windows project recovery verification](windows-project-recovery.md) records coordinated writes, interrupted publication and recovery evidence.

[Windows pattern composition verification](windows-pattern-composition.md) records migration, playback and native and external composition parity.

[Windows musical timeline verification](windows-musical-timeline.md) records rational timing, format 3 recovery, conductor editing and external timing parity.

[Windows native production verification](windows-native-production.md) records native instrument and stereo mixer verification, candidate feedback, mono compatibility and short dense callback observations.

[Windows device provider verification](windows-device-providers.md) records the ARCH-001 candidate, provider boundaries and extensibility, previous adapter compatibility, exact WAV comparisons and the paired callback probe.

[Windows asset and sampler verification](windows-audio-assets-sampler.md) records the format 6 and production sample candidate, managed storage and recovery, independent MCP access, native asset selection and device playback.

[Windows Channel Rack verification](windows-channel-rack.md) records PATTERN-002 playback, desktop editing, format 7 persistence and independent MCP parity.

[Black Voltage listening failure](black-voltage-listening-failure.md) records the owner's rejected composition, reproducible MIDI overlaps and proposed MCP tools for harmonic inspection and audition.

[Listening analysis validation](listening-analysis-validation.md) independently validates `loudness` (ITU-R BS.1770-4, EBU Tech 3341/3342), `bands` (naive DFT and analytic references) and `stereo` (closed-form cases) for ANALYSIS-001.

[Sound tag accuracy](sound-tags.md) measures the kind, sound, class, root, key and tempo that the sample library shows, by confidence, for #249.

[Sample analysis accuracy](sample-analysis.md) measures notes, keys, tempo and phrase cuts of audio assets on rendered instruments, synthetic singing, drum patterns and mixes for #154.

[Production export verification](windows-production-export.md) records the long-form, native and publication evidence. The [pending owner acceptance inventory](owner-acceptance.md) collects practical checks and build references across increments. [Headless package](headless-package.md) records the packaged `kj-headless`/`kj-script` artifacts, checksums, notices and the four guide examples. [Headless overwrite protection](headless-overwrite.md) records #338 step 2 stage 1: refusal of existing outputs, atomic publication, rerun guide checks and measured Linux glibc requirement.
[Headless mono and loudness](headless-mono-loudness.md) and [headless loop export](headless-loop.md) record #338 step 2 stages 2 and 3: fold-down, targets with true-peak ceiling, independent meter, WAV loop points and steady-state comparisons. [Headless batch assets](headless-batch.md) records stage 4: versioned descriptions, validation places, manifest and hashes, partial failures, overwrite, bounded jobs and cancellation.

[Retained processor foundation](windows-retained-processors.md) records the first fixture and original admission risks.

[RT-001 processor lifecycle, dense replacement and external MCP](windows-processor-lifecycle.md)

[PLUGIN-001 Windows VST3 instruments](windows-vst3-instruments.md)

[ROUTE-001 serial stereo routing and mixer](windows-routing.md)

[UX-001 Windows workspace](windows-workspace.md) records matched session comparisons, builds, native input and remaining acceptance.

[Cloud continuation of UX-002 and MIX-002](../archive/cloud-continuation.md) records the Linux build, Xvfb desktop tests and the Windows checks still owed for cursor zoom, owned windows and automatic VST3 discovery.
