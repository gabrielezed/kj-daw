# Factory levels of Drum and Wave Synth

The factory sounds of the [Drum](native-drum.md) and the patches of the [Wave Synth](native-wave-synth.md) make a first balance with every fader at 0 dB ([#229](https://github.com/gabrielezed/kj-daw/issues/229)). Each role has a target, and a sound stays within its range, so a dense kick is still louder than a short one.

**Status:** measured. The owner approved the balance by listening on December 28, 2026, from before and after renders of House, Warm Classic and Breakcore with a bass, a lead and a pad.

## Targets

Two bars at 120 BPM and velocity 100. Loudness is the loudest 3 s (BS.1770 short-term).

| Role | Phrase | Target | Range | Sounds before #229 |
| --- | --- | --- | --- | --- |
| Kick | Quarter notes | -26 LUFS | ± 2 LU | -21.9 to -11.7 |
| Snare | Beats 2 and 4 | -31 LUFS | ± 2 LU | -30.4 to -19.8 |
| Hat | Eighths | -36 LUFS | ± 2 LU | -41.8 to -26.0 |
| Open hat | Off-beats | -34 LUFS | ± 2 LU | -38.5 to -25.8 |
| Ride | Quarter notes | -34 LUFS | ± 2 LU | -30.4 to -27.5 |
| Crash | Once a bar | -32 LUFS | ± 2 LU | -27.7 to -22.1 |
| Tom | Six hits a bar | -28 LUFS | ± 2 LU | -20.9 to -20.2 |
| Percussion | Six hits a bar | -32 LUFS | ± 2 LU | -36.5 to -15.1 |
| Bass | Eighths from C2 to D#3 | -24 LUFS | ± 1 LU | -22.4 to -21.4 |
| Lead | Eighths from G4 to D#5 | -27 LUFS | ± 1 LU | -21.9 to -20.8 |
| Pad | Two chords of five notes | -31 LUFS | ± 1 LU | -21.2 to -20.7 |
| Keys | Four chords of five notes | -29 LUFS | ± 1 LU | -23.2 to -19.6 |

- The targets are lower than the old levels of kicks, toms, percussion, leads, pads and keys, and close to those of snares and basses. This leaves headroom: kick, snare, hats, bass, lead and pad of one family together stay below -1 dBTP without a limiter. All eight sounds of a kit at once can still pass full scale.
- Hats read quieter in LUFS than they sound, because they are short. Compare a sound with others of its role, not with other roles.
- The sounds are stored with their level, so projects that already use one do not change. The name of the sound no longer shows in the **Load Sound** or **Load Patch** menu of those tracks, because their level differs from the new one.
- A new Drum or Wave Synth before a sound is loaded keeps its default level.

`tests/unit/factory_levels.cpp` checks every sound against its role. `kj-tests "[levels-table]"` prints the table below.

## Measured

Peak is dBTP. Low, middle and high are the energy below 250 Hz, up to 4 kHz and above, in dB relative to a full-scale sine. GCC 13, 48 kHz, December 28, 2026.

| Sound | Role | Peak | Loudness | Low | Middle | High |
| --- | --- | --- | --- | --- | --- | --- |
| Warm Kick | Kick | -13.8 | -26.8 | -23.3 | -58.5 | -88.8 |
| Warm Sub | Kick | -16.1 | -25.7 | -23.1 | -61.9 | -94.4 |
| Warm Snare | Snare | -8.9 | -31.8 | -37.1 | -43.5 | -38.5 |
| Warm Clap | Snare | -9.3 | -30.9 | -71.4 | -33.2 | -43.4 |
| Warm Rim | Percussion | -11.6 | -33.8 | -59.4 | -34.9 | -61.1 |
| Warm Hat | Hat | -9.3 | -37.8 | -124.5 | -69.7 | -42.8 |
| Warm Open Hat | Open hat | -11.2 | -35.5 | -119.2 | -64.9 | -40.1 |
| Warm Cowbell | Percussion | -19.2 | -31.4 | -73.5 | -31.9 | -60.8 |
| Punch Kick | Kick | -13.1 | -26.6 | -24.0 | -44.5 | -72.6 |
| Punch Snare | Snare | -9.5 | -31.7 | -37.3 | -40.2 | -38.4 |
| Punch Clap | Snare | -10.7 | -30.5 | -74.1 | -33.5 | -42.0 |
| Punch Tom | Tom | -16.1 | -27.9 | -27.4 | -49.6 | -80.4 |
| Punch Hat | Hat | -10.0 | -37.4 | -124.4 | -74.5 | -42.5 |
| Punch Open Hat | Open hat | -12.8 | -35.3 | -119.0 | -70.1 | -40.1 |
| Punch Ride | Ride | -19.5 | -34.1 | -95.6 | -53.1 | -40.1 |
| Punch Crash | Crash | -18.4 | -32.7 | -117.1 | -54.2 | -41.3 |
| House Kick | Kick | -12.3 | -26.9 | -24.8 | -41.6 | -75.6 |
| House Deep Kick | Kick | -12.7 | -27.1 | -24.1 | -51.5 | -92.4 |
| House Snare | Snare | -8.0 | -31.4 | -37.2 | -39.4 | -38.4 |
| House Clap | Snare | -10.5 | -31.0 | -78.4 | -35.0 | -41.5 |
| House Hat | Hat | -11.6 | -35.4 | -124.1 | -71.4 | -41.2 |
| House Open Hat | Open hat | -13.8 | -33.4 | -120.3 | -65.6 | -38.7 |
| House Shaker | Percussion | -14.5 | -33.5 | -120.5 | -52.6 | -38.1 |
| House Tom | Tom | -16.4 | -28.2 | -28.1 | -45.4 | -81.7 |
| Techno Kick | Kick | -16.5 | -25.7 | -22.3 | -39.3 | -67.2 |
| Techno Rumble | Kick | -20.7 | -27.3 | -23.7 | -53.2 | -100.8 |
| Techno Snare | Snare | -13.9 | -30.0 | -36.2 | -35.7 | -39.6 |
| Techno Clap | Snare | -10.3 | -31.4 | -66.2 | -32.9 | -48.0 |
| Techno Hat | Hat | -11.2 | -37.1 | -80.7 | -64.5 | -41.6 |
| Techno Open Hat | Open hat | -15.1 | -34.2 | -84.8 | -58.0 | -38.5 |
| Techno Ride | Ride | -21.5 | -33.5 | -86.2 | -57.5 | -38.3 |
| Techno Blip | Percussion | -14.7 | -32.3 | -51.0 | -32.9 | -71.1 |
| Hardcore Kick | Kick | -19.9 | -24.7 | -22.1 | -35.0 | -55.6 |
| Hardcore Long Kick | Kick | -17.7 | -25.6 | -25.3 | -34.0 | -54.3 |
| Hardcore Hollow Kick | Kick | -15.2 | -26.0 | -25.1 | -34.0 | -54.1 |
| Hardcore Snare | Snare | -17.3 | -29.3 | -34.5 | -36.8 | -36.7 |
| Hardcore Clap | Snare | -14.3 | -30.2 | -75.8 | -33.6 | -41.1 |
| Hardcore Hat | Hat | -16.1 | -35.1 | -77.3 | -60.2 | -39.7 |
| Hardcore Open Hat | Open hat | -19.7 | -32.3 | -71.2 | -54.4 | -36.7 |
| Hardcore Crash | Crash | -21.6 | -31.1 | -77.7 | -48.9 | -39.2 |
| Breakcore Kick | Kick | -13.6 | -26.7 | -24.9 | -41.7 | -64.8 |
| Breakcore Snare | Snare | -10.4 | -30.9 | -35.5 | -37.6 | -38.3 |
| Breakcore Tight Snare | Snare | -8.1 | -31.9 | -58.3 | -33.6 | -40.1 |
| Breakcore Ghost | Percussion | -12.6 | -33.8 | -38.6 | -39.4 | -45.3 |
| Breakcore Hat | Hat | -13.5 | -35.8 | -124.3 | -67.4 | -40.4 |
| Breakcore Open Hat | Open hat | -15.4 | -33.4 | -119.7 | -62.9 | -38.8 |
| Breakcore Ride | Ride | -18.4 | -34.4 | -79.3 | -53.9 | -39.1 |
| Breakcore Zap | Percussion | -21.0 | -30.6 | -37.2 | -33.6 | -50.3 |
| Industrial Kick | Kick | -18.1 | -25.1 | -21.6 | -36.7 | -60.9 |
| Industrial Slam | Snare | -14.1 | -29.7 | -32.7 | -35.4 | -41.9 |
| Industrial Anvil | Percussion | -19.6 | -31.0 | -54.6 | -33.9 | -40.3 |
| Industrial Pipe | Percussion | -20.6 | -30.6 | -50.8 | -31.5 | -66.4 |
| Industrial Plate | Percussion | -24.7 | -30.6 | -64.0 | -35.7 | -42.4 |
| Industrial Steam | Percussion | -21.1 | -31.6 | -100.6 | -43.4 | -36.5 |
| Industrial Hat | Hat | -21.3 | -34.5 | -71.6 | -44.6 | -40.2 |
| Industrial Rattle | Percussion | -17.3 | -32.5 | -72.4 | -39.2 | -40.3 |
| Low Conga | Percussion | -18.0 | -31.0 | -31.1 | -47.1 | -82.7 |
| High Bongo | Percussion | -15.8 | -32.0 | -51.0 | -32.5 | -75.4 |
| Round Tom | Tom | -16.3 | -27.7 | -26.7 | -53.7 | -86.5 |
| Claves | Percussion | -15.9 | -32.3 | -95.4 | -36.2 | -64.2 |
| Wood Block | Percussion | -13.9 | -32.4 | -66.6 | -33.2 | -69.5 |
| Maracas | Percussion | -10.4 | -33.5 | -120.7 | -58.4 | -37.9 |
| Tambourine | Percussion | -15.4 | -33.0 | -84.6 | -65.3 | -37.8 |
| Triangle | Percussion | -26.7 | -30.9 | -78.6 | -62.6 | -35.1 |
| Round Bass | Bass | -17.6 | -24.0 | -21.3 | -41.2 | -94.6 |
| Wide Bass | Bass | -15.8 | -24.0 | -22.3 | -31.9 | -94.8 |
| Rubber Bass | Bass | -16.8 | -24.0 | -23.5 | -30.1 | -64.0 |
| Talking Bass | Bass | -15.6 | -24.0 | -24.9 | -26.1 | -67.3 |
| Silk Lead | Lead | -24.2 | -27.0 | -41.1 | -27.2 | -48.6 |
| Bright Lead | Lead | -17.2 | -27.0 | -73.6 | -28.2 | -40.2 |
| Reed Lead | Lead | -24.0 | -27.0 | -71.8 | -27.8 | -45.9 |
| Wire Lead | Lead | -22.0 | -27.0 | -67.8 | -27.9 | -40.4 |
| Warm Pad | Pad | -20.8 | -31.0 | -35.2 | -34.4 | -78.5 |
| Drift Pad | Pad | -20.6 | -31.0 | -36.8 | -34.1 | -64.0 |
| Breath Pad | Pad | -19.9 | -31.0 | -43.8 | -34.2 | -56.0 |
| Glass Pad | Pad | -20.5 | -31.0 | -40.3 | -34.3 | -56.2 |
| Soft Keys | Keys | -14.5 | -29.0 | -35.5 | -29.8 | -55.4 |
| Drawbar Keys | Keys | -18.2 | -29.0 | -36.9 | -29.7 | -56.3 |
| Short Pluck | Keys | -10.0 | -29.0 | -35.6 | -30.5 | -57.1 |
| Wooden Bars | Keys | -12.3 | -29.0 | -34.8 | -30.6 | -50.8 |
