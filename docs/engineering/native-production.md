# Track instruments and stereo mixing

[ADR-015](../decisions/0015-native-track-processing.md) records the first production signal path. [ADR-016](../decisions/0016-device-provider-boundaries.md) establishes the current provider ownership, editor and preparation boundaries. [Project format](project-formats.md) defines persistence. [Audio jobs](render-analysis.md#production-stereo) defines external results and resource limits.

## Instruments

Each track has one instrument slot identified by its track ID. The slot is independent of the source library and placement IDs. Instrument replacements are reversible project edits. Reference Sine (`kj.reference-sine`) has no editable parameters. Poly Synth (`kj.poly-synth`) retriggers each occurrence from phase zero and uses linear attack, decay and release. A note-off affects only its own occurrence. Note-on velocity is multiplied by the instrument output level. Envelope and oscillator phase can be evaluated at any frame, including a seek or a render excerpt that begins mid-note.

| Stable parameter ID | Numeric alias | Name | Unit | Range | Default |
| --- | --- | --- | --- | --- | --- |
| `waveform` | 0 | Waveform | Enum | 0 sine, 1 triangle, 2 saw, 3 square | Triangle |
| `level` | 1 | Level | Linear permille | 0–1,000 | 180 |
| `attack` | 2 | Attack | Milliseconds | 0–2,000 | 8 |
| `decay` | 3 | Decay | Milliseconds | 0–2,000 | 120 |
| `sustain` | 4 | Sustain | Linear permille | 0–1,000 | 650 |
| `release` | 5 | Release | Milliseconds | 0–2,000 | 160 |

Schedule limits include release. Whole production renders and the transport process the last admitted release even after the arrangement cursor reaches its last tick. An explicit excerpt is a half-open interval within the arrangement. It evaluates intersecting releases from earlier notes and emits exactly that interval. Stop and seek reset the transport coordinate. Instrument, tempo and device-rate changes replace the schedule and reconstruct at the last accepted arrangement tick. Poly Synth uses the same fixed-cost sample kernel for auditions, live playback and production render.

The piano roll auditions the instrument of its selected placement. A source opened from the pattern library auditions with Reference Sine, as stated in the editor context. The short monophonic audition is a separate transient voice. Each request replaces the last. Stop, project replacement and device restart clear it, and track or instrument changes invalidate the old context.

## Mixer

Track gain and master gain use integer centi-dB. The normal range is −60 to +12 dB, with 0 dB as the default. Gain is `10^(centi-dB / 2000)`. The special value −6001 selects exact silence and displays as `-inf dB`. Pan is a signed integer from −1,000 (hard left) to +1,000 (hard right), with default 0. Convert to angle `pi * (pan + 1000) / 4000`, then multiply mono by the cosine for left and sine for right. Hard endpoints have exact silence in the opposite channel.

Mute takes precedence over solo. With any solo enabled, only unmuted soloed tracks are heard. Clearing the last solo restores all unmuted tracks. Solo is for listening: it makes no undo step and exports ignore it unless asked ([ADR-073](../decisions/0073-solo-is-for-listening.md)). Analytic scheduling keeps every voice at its correct phase and envelope under muting or soloing. A fully suppressed track needs no oscillator processing after its gain transition. The master sums in track order with float headroom, applies master gain and protects the output with a final clamp. WAV conversion rounds to signed PCM16 in the range −32767…32767. There is no normalization.

Changed mixer controls reuse the immutable occurrence schedule. The callback interpolates gain, pan coefficients, mute/solo gains and master over 5 ms from the last applied coefficients. The historical live level is expressed in the same coefficient domain so the first edit also ramps from the preceding signal. Static offline renders use the target coefficients throughout. Live and offline production use the same summation and oscillator kernel in blocks of up to 256 frames. Under equal static settings, sample rate and frame position, float values agree within the precision of PCM16 quantization. The device may apply its own conversion or downmix. KJ sends L and R to the first two active outputs and averages them when a single output is available.

Track meters measure stereo peak after pan and gain, before master gain. Master meters measure post-master, pre-clamp peak. Callback peak readings use linear full-scale units and a 250 ms exponential decay, with decayed values below −60 dBFS displayed as silence. The desktop samples the readings at 30 Hz. Master clipping lights for one second of playback when either channel exceeds 1. Audition is outside these meters. Stop and stale generations clear readings. Runtime readers need project and transport read grants for track-addressed meters.

The legacy mono export continues to use the historical Reference Sine renderer and its 0.18 velocity scale, regardless of production edits. Legacy live playback with default Reference Sine, gain, pan, mute and solo retains the 0.13 velocity scale and sends the same signal to both outputs. A project with any native instrument or mix change uses stereo production in the desktop. Explicit production WAV and jobs always use the stereo panning law and the production Reference Sine level of 0.18.

## Desktop walkthrough

1. Use **File → New**, then **+ MIDI Track** and double-click the arrangement to place a clip.
2. Select the track and choose **Track → Track Instrument…**. Select **Poly Synth**, set its waveform and envelope, and use **Audition**. Double-click the clip and enter notes in the piano roll. Use **Duplicate Linked** for repetitions and **Make Unique** for an independent variation.
3. Use **View → Mixer** or **Ctrl+M**. Each strip selects its track, opens that track's instrument editor, and provides gain, pan, mute, solo and stereo meters. The master stays alongside the horizontally scrollable track strips.
4. Press **Space** to play. Drag a fader or pan slider and release to commit one undoable change. Enter a value in the text box for an exact edit. Instrument sliders use the same gesture boundary. Undo with **Ctrl+Z**, redo with **Ctrl+Shift+Z**.
5. Save, reopen and use **File → Render…**. The **Export Reference Mono WAV…** action selects the compatibility renderer.

The test fixture `tests/fixtures/copper-coast.kj` is a two-tempo eight-bar composition. Open a copy to edit it. Bass, harmony and lead use different oscillator settings, gains and positions. The arrangement repeats linked patterns and resolves the lead with an independent variation.
