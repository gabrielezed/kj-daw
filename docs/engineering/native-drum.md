# Drum

`kj.drum` ([#210](https://github.com/gabrielezed/kj-daw/issues/210)) plays **one drum or percussion sound per track**. It layers four sources that start on the same frame: a tone, noise, metal and an assigned sample. It is a `RetainedProcessor` ([ADR-021](../decisions/0021-retained-processors.md)) that depends only on `kj_device_contracts`.

## Start

- **One sound:** in the Channel Rack, **+ Lane → New Drum Sound**, then a family and a sound. KJ adds the track and its lane.
- **Several sounds:** **+ Lane → New Drum Kit**, then a family. Switch off what you do not need, listen with **Hear**, and click **Add Tracks**. The tracks play into a new mixer group. One Undo removes everything.
- **Your own sample:** in the panel choose it under **Sample** and turn up its **Level**. Lower or silence the other sources, or keep them as layers.
- **Agents:** `devices.assign-instrument TRACK "kj.drum"`, then `devices.invoke TRACK "load-sound" "sound=i:N"`. Discovery lists the sounds as choices with their `group`. A kit is a batch of tracks, or a [project description](project-descriptions.md).

## Sounds

`load-sound` replaces every setting in one undo step. An assigned sample stays, at level zero. All 64 sounds are synthesized. The number is the family times 100 plus the position from 0, for example `403` for Hardcore Snare.

| N | Family | Sounds |
| --- | --- | --- |
| 0 | Warm Classic | Kick, Sub, Snare, Clap, Rim, Hat, Open Hat, Cowbell |
| 100 | Punch Classic | Kick, Snare, Clap, Tom, Hat, Open Hat, Ride, Crash |
| 200 | House | Kick, Deep Kick, Snare, Clap, Hat, Open Hat, Shaker, Tom |
| 300 | Techno | Kick, Rumble, Snare, Clap, Hat, Open Hat, Ride, Blip |
| 400 | Hardcore | Kick, Long Kick, Hollow Kick, Snare, Clap, Hat, Open Hat, Crash |
| 500 | Breakcore | Kick, Snare, Tight Snare, Ghost, Hat, Open Hat, Ride, Zap |
| 600 | Industrial | Kick, Slam, Anvil, Pipe, Plate, Steam, Hat, Rattle |
| 700 | Percussion | Low Conga, High Bongo, Round Tom, Claves, Wood Block, Maracas, Tambourine, Triangle |

The levels follow the role of each sound, so a kit starts balanced with every fader at 0 dB ([factory levels](factory-levels.md)).

Key 60 plays each sound as designed. With **Keys** on, as in the subs, toms and hardcore kicks, other keys tune it, for example for a kick melody.

## Tune to Key

**Tune to Key** in the Tone section moves the tone to the nearest root or fifth of the key of the song. The menu shows the note, its frequency and the change in cents for each key, and a choice is one undo step. In F sharp the House Kick goes from 51.9 Hz to F#1 at 46.25 Hz, 200 cents down.

- **Agents:** `devices.query` with `key-tuning` and `key=i:6` answers with `note`, `degree` (root or fifth), `frequency` and `cents`. `devices.invoke TRACK "tune-to-key" "key=i:6"` applies it. Keys count semitones from C, 0 to 11. Send one operation per drum in one batch to tune a kit.
- Both refuse a drum without a clear tone: the tone is off, buried under the other sources, very short, or still sweeping when it has faded by 20 dB.
- Only `tone-pitch` changes. Noise, metal and the sample stay. An automation lane on the pitch still wins. With **Keys** on, the note is the one of the root key.

## Hits

- **Overlap** off: a new hit cuts the one before with a fade of 5 ms. On: up to eight ring together. Notes of one chord never cut each other.
- **Note: Gate** ends the hit with the note, over **Release**. One hat track then plays closed and open hats with short and long notes.
- **Vary** moves level (up to 2 dB), pitch (30 cents), decays and cutoffs (10 %) from hit to hit, never the timing. The seed is the place in the song, so every render is the same.
- **Velocity Tone** makes softer hits darker, by up to four octaves of high cut, and halves the sweep.
- CC 7 and CC 11 scale the level by `(value / 127)²`. Pitch bend moves two semitones when Keys is on.
- A knob, an undo and automation reach the ringing hit. The noise filter type and spacing, the bursts, the click and the region and direction of the sample count from the next hit. A changed sample starts a new instance.

## Signal path

| Stage | Definition |
| --- | --- |
| Decays | The time to fall by 60 dB. Percent levels are `(percent / 100)²` |
| Tone | Sine from phase 0 at `pitch × 2^(sweep / 12 × d(t))`, where `d` falls by 60 dB in Sweep Time. The second partial fades twice as fast. The click is a sine cycle of 1 ms |
| Noise | White, through a state variable filter. Bursts fall by `e^−5` in one Spacing, and the last one uses Decay |
| Metal | Squares at 205.3, 304.4, 369.6, 522.7, 540 and 800 Hz ([TR-808 cymbal study](https://speech.di.uoa.gr/ICMC-SMC-2014/images/VOL_2/1453.pdf)) from band-limited tables, then 24 dB per octave of high-pass |
| Sample | 48-point windowed sinc over copies at half, quarter and lower rates. The last millisecond of the region fades |
| Shape | Drive `tanh(k x) / tanh(k)` with `k = 10^(dB / 20) − 1` and first-order antiderivative anti-aliasing, then low cut and high cut, 12 dB per octave. Velocity and Level come last, so soft hits keep the same distortion |

Settings move on ticks of 16 frames of the arrangement, so every block split gives the same bytes.

**Tail.** The device reports its longest audible source when it starts, at least one second and at most 120. Decays can still move while it plays. A decay that is automated or raised far beyond the starting value can be cut at the very end of an export.

## Measurements

GCC 13, 48 kHz unless stated, December 25, 2026.

| What | Result |
| --- | --- |
| Metal, energy outside its harmonics below 20 kHz, −24 to +36 st at 44.1, 48 and 96 kHz | −67 dB at worst (−24 st), below −86 dB from 0 st up |
| Sample, folded energy for sines from 1 to 19 kHz, −12 to +48 st | −79.8 dB at worst |
| Drive, folded energy: 220 Hz sine at 36 dB, 1.5 kHz at 36 dB | −76.6 dB, −120 dB |
| Drive, 4 kHz sine at 18 and 36 dB | −35 dB, −22 dB |

Drive runs without oversampling: hard drive on a tone above about 2 kHz folds audibly. Use the [Distortion](native-distortion.md) insert with oversampling for that.

Cost on one core of a 2.1 GHz cloud Xeon at `-O3`, 48 kHz, 512 frames:

| What | Cost |
| --- | --- |
| Factory sounds, each playing sixteenths at 120 BPM | 0.17 % on average, 0.31 % at most |
| One hit: tone, noise, metal | 0.09 %, 0.05 %, 0.13 % |
| One hit with tone, noise, metal, drive and both cuts | 0.33 % |
| One hit of a stereo sample that is transposed or has another rate | 0.47 % |

The goal of #210, 0.2 % for a hit with every source, is met by the factory sounds on average but not by a full hit. A sample at its own speed and rate is read directly and costs little.

## Panel

The dedicated panel is in `providers/native/drum/panel/`. The screen shows the level of every source and the pitch of the tone over time, and follows a knob while it moves. The lamp of a section is lit when its source sounds. **HIT** plays the drum; lower on the pad is softer. Markers over the waveform set the played part of the sample.

`detect-pitch` estimates the pitch of the played part of the sample, to tune the tone under it.

## Limits

- Seeking starts silent: a cymbal that began before the playhead does not sound.
- Two tracks with the same settings and notes get the same noise, so doubling them only makes them louder.
- A preset leaves the assigned sample out ([ADR-079](../decisions/0079-device-presets.md)).
- An audio file dropped on the panel is not assigned yet: import it, then choose it in the panel.
- `kj.drum` omits `written_pitch` ([ADR-110](../decisions/0110-fit-rhythm-and-candidates.md)): `root` is independent of `tone-pitch` in Hz, `One Shot` decays decouple hit length from written notes, and sample/metal layers cannot be stated from parameters alone. Sample fit analyzes its audio instead.
