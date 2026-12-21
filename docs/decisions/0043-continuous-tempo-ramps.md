# ADR-043 | Continuous tempo ramps

Status: proposed for TIME-002 (specification and core). Extends [ADR-014](0014-project-timing-maps.md) and the [timing contract](../engineering/timing-maps.md).

**Context.** Projects support stepped tempo and meter maps with exact rational endpoints ([ADR-014](0014-project-timing-maps.md)), but gradual accelerandos and ritardandos require linear tempo transitions between points without rewriting MIDI ticks or drifting between live playback and offline rendering.

**Decision.** Add an optional linear ramp flag to each tempo point and evaluate ramped segments with closed-form integration in `TempoIndex`.

- **Storage and model.** `TempoPoint` gains `bool ramp{false}`. Setting `ramp` on point $i$ means the segment from point $i$ (`start` $= t_0$, `milli_bpm` $= B_0$) to the next point $i + 1$ ($t_1$, $B_1$) ramps linearly in BPM over ticks. If `ramp` is `false`, if $B_1 = B_0$, or if point $i$ is the last tempo point, the segment stays stepped at constant $B_0$. Allowing `ramp = true` on the final point (where it evaluates as constant until a later point is added) keeps point removal and reordering independent of neighbor flags.
- **Format 17.** Project format 17 (`KJ-PROJECT 17`) appends `1` to a `tempo` record when `ramp` is `true` (`tempo ID START MILLI_BPM 1`); stepped points keep three fields (`tempo ID START MILLI_BPM`). Readers for format 17 accept an optional binary `0` or `1` fourth field and reject any other token. Formats 3–16 migrate with `ramp = false` on every point without altering entity IDs or reference audio.
- **Interpolation.** On an active ramp segment of length $L = t_1 - t_0 > 0$ and offset $u = t - t_0 \in [0, L]$, the instantaneous tempo in milli-BPM is linear over ticks:
  $$B(u) = B_0 + \frac{B_1 - B_0}{L}\, u$$
  `tempo_at(tick)` evaluates this in 64-bit integer arithmetic with round-to-nearest milli-BPM (half away from zero), matching $B_0$ at $t_0$ and $B_1$ at $t_1$.
- **Closed-form tick-to-frame integration.** At output rate $R$ (sample rate 8,000–192,000 Hz, or $R = 1\,000$ for milliseconds), one tick at tempo $B$ milli-BPM lasts $125 R / (2 B)$ units. Integrating continuously over $[0, u]$ gives the closed form (no tick stepping):
  $$\Delta F(u) = \int_0^u \frac{125 R}{2\, B(x)}\, dx = \frac{125 R \cdot L}{2 (B_1 - B_0)} \operatorname{log1p}\!\left(\frac{(B_1 - B_0)\, u}{B_0\, L}\right)$$
  with $r(u) = \frac{(B_1 - B_0) u}{B_0 L}$ and the equivalent Taylor form $\frac{125 R}{2 B_0}\, u \cdot (1 - r/2 + r^2/3)$ when $|r| < 10^{-12}$ to avoid cancellation on shallow ramps.
- **Closed-form inverse.** Given a target frame $F$ inside segment $i$, the continuous tick offset $u$ solving $\text{frac}_i + \Delta F(u) = (F - \text{frame}_i + 1)$ is obtained directly via:
  $$u = \frac{B_0\, L}{B_1 - B_0} \operatorname{expm1}\!\left(\frac{2 (B_1 - B_0)}{125 R \cdot L}\, D\right), \quad D = (F - \text{frame}_i + 1) - \text{frac}_i$$
  and refined locally against the forward floor rule so the returned tick $t$ always satisfies `frame(t) <= F` and `t == max_tick || frame(t + 1) > F`.
- **Bounds and rounding.** Tempo bounds remain 10,000–999,000 milli-BPM, ticks 0–1,000,000,000, rates 8,000–192,000 Hz (and 1,000 for milliseconds) and at most 4,096 tempo points.
  - When no segment in the map is an active ramp, `TempoIndex` uses the exact `Natural` rational prefix path of ADR-014, preserving bit-identical stepped endpoints.
  - When any segment is an active ramp, `TempoIndex` accumulates each segment's whole frames (`uint64_t`) and fractional remainder (`double` in $[0, 1)$) separately across all segments and floors once at the cumulative endpoint. Stepped segments within a mixed map split exact integer quotient and exact fractional remainder before adding into the accumulator.
  - Segment-start frames are fixed during preparation from $\Delta F(L)$; interior lookups clamp at most to the next segment's start frame so `frame(t)` is strictly non-decreasing everywhere under IEEE-754 rounding.
  - Live playback (`prepare_playback`) and offline rendering (`render_signal`, `render_production_signal`, `export_wave`) share `TempoIndex`, producing identical note, region and bar endpoints. Retained processors receive instantaneous `tempo_at(tick)` per block. Meter positions remain independent of tempo.
- **API and commands.** Add `SetTempoRamp` registered as `tempo.set-ramp point:tempoPointId ramp:u32` (0 or 1) in the widest discovery profile (`discover-routing`), preserving earlier profiles and existing `tempo.edit-point` arity. Semantic project diff (`project_entities`) exposes `ramp` on each `tempo` entity.
- **Out of scope.** Desktop conductor ramp authoring and exposing `ramp` on live `tempo.list` / MCP reads are tracked as TIME-002 follow-ups in the [backlog](../roadmap/backlog.md).

**Alternatives.** Stepping tick by tick or sub-segmenting into piecewise-constant chunks was rejected: it accumulates drift, makes long ramps slow to prepare and breaks closed-form invertibility. Interpolating linear in seconds-per-tick ($1/B$) was rejected: musicians author ramps in BPM, and the logarithmic integral of linear BPM is closed-form and cheap in double precision. Adding a required fourth field to `tempo.edit-point` was rejected: it would break existing edit batches and older discovery clients.

**Consequences.** Stepped projects are completely unchanged in runtime math and on-disk `tempo` records. Ramped projects evaluate forward and inverse timing in $O(\log N)$ real-time-safe lookups with no allocations or locks. Adding `ramp` to live `tempo.list` and `services/mcp/tests/field_coverage.py` is required before shipping GUI ramp editing (Full API Coverage invariant).

**Reconsider** if curved (exponential/Bezier) tempo ramps, higher-than-double cross-platform determinism for extreme sub-sample ramp boundaries, or sample-anchored audio stretching across ramps become required.
