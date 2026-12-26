# IR Loader

`kj.convolver` (schema 1) is the native convolution of MIX-011 ([#237](https://github.com/gabrielezed/kj-daw/issues/237)). Its one job is to play a channel through an impulse response (IR), such as a guitar cabinet or a room. Cuts and tone belong to the [EQ](native-equalizer.md), distortion to the [Distortion](native-distortion.md) before it. Code: `providers/native/convolver/`, with the convolution in `providers/native/dsp/convolution.hpp`. Discovery publishes the parameters.

## Use

- **In KJ:** add **IR Loader** to a channel. Drop a WAV on slot A, click the empty slot, or choose an audio asset of the project. The arrows go to the previous and the next asset, so you can compare cabinets while the song plays.
- **Two IRs:** load a second file in slot B and turn **Blend**. **Delay B** and **Invert** align two microphones. The response screen shows where they cancel.
- **A room:** lower **Mix**, and shorten the tail with **Length**.
- **Agents:** `assets.import`, `inserts.add CHANNEL "kj.convolver" 0`, then `inserts.bind-audio CHANNEL SLOT "ir-a" ASSET`. The queries `ir-info` and `response` describe a file before anyone listens.

![IR Loader panel with two impulse responses, their frequency response and the knobs](../images/ir-loader.png)

## Signal path

```text
input --+--> convolution with A --+-- blend --+-- mix --> level --> output
        +--> convolution with B --+           |
        +-------------------------------------+
```

- **Mono or stereo.** A mono IR plays on both sides. A stereo IR plays its left channel on the left and its right channel on the right.
- **Blend is linear**, `(1 − b) × A + b × B`, because two microphones of one cabinet are the same sound twice. A slot that is alone always plays in full.
- **No latency.** The first 64 samples are a direct filter. The rest are partitions of 64, 512 and 4,096 samples in the frequency domain, each ready before it is due (W. G. Gardner, "Efficient Convolution without Input-Output Delay", J. Audio Eng. Soc., 1995). A negative Delay B therefore holds A back.
- **Even load.** Transforms and products are spread over ticks of 64 samples at fixed places of the stream. No block pays for a whole transform, and the result does not depend on how the host divides its blocks.

## Preparing a file

1. Start skips the beginning, and Length ends the file with a fade of up to 50 ms. An IR longer than 10 s is shortened: 10 s is the longest tail that a render can reach back for ([ADR-047](../decisions/0047-windowed-render-budgets.md)).
2. A file at another rate is converted to the rate of the session. The kernel has minimum phase, because an IR often starts at its very first sample and a symmetric filter would ring before it. It delays the sound by about 2 to 3 samples of the lower rate.
3. An end that is 120 dB below the whole is left out, because it only costs time.
4. **Auto Level** weighs the spectrum of the file like music, 3 dB less per octave from 40 Hz to 10 kHz, and brings it to that of a wire. It depends only on the file, never on the sound that passes.

## Changes while it plays

Blend, Mix and Level glide in about 5 ms and take automation. The others make a new response. A worker thread prepares it, and the audio thread then fades the **input** from the old convolution to the new one in 20 ms while the old one rings out. A knob that moves on replaces what waits, so only the last value is prepared. The worker also frees the old response.

## Evidence

`tests/unit/convolver.cpp` compares the convolution with the direct sum for ten lengths from 1 sample to 10 s, mono and stereo. It covers the null of a one-sample IR, block splits, blend, delay, polarity, file and session rates, automatic level, changes during a tone, allocation, missing files, queries and every operation. `tests/desktop/EffectVerification.cpp` uses the panel.

Measured on December 26, 2026, x86-64 GCC 13 `-O3`, Xeon at 2.3 GHz, stereo at 48 kHz, share of one core:

| Response | Goal of #237 | Blocks of 64 | Blocks of 256 | 99 % of the blocks of 64 stay below |
| --- | --- | --- | --- | --- |
| 200 ms, one IR | 1 % | 0.85 % | 0.86 % | 2.2 % |
| 200 ms, two IRs | | 1.4 % | 1.4 % | 3.2 % |
| 5 s, one IR | 5 % | 1.25 % | 1.25 % | 4.0 % |
| 10 s, two IRs, the longest | | 2.9 % | 2.9 % | 6.0 % |

Preparing a cabinet takes 2 ms and a room of 5 s takes 35 ms, on the worker thread.

Listening by the owner is open, and so are ready-made IRs, presets that carry their audio, true stereo files with four channels and browsing a folder.
