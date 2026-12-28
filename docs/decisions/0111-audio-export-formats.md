# ADR-111 Audio export formats: FLAC, OGG Vorbis and MP3

Status: proposed (issue [#255](https://github.com/gabrielezed/kj-daw/issues/255), EXPORT-002; FLAC and OGG Vorbis implemented first, MP3 follows in a second change).

## Context

[ADR-061](0061-render-options.md) and [ADR-074](0074-separate-track-files.md) export a master mix and separate track files as WAV only. Musicians who want lossless archival files (FLAC) or smaller sharing files (OGG Vorbis or MP3) have to convert exported WAV files in another program.

JUCE 8.0.13 bundles FLAC and Ogg Vorbis writers, but only the desktop links JUCE; `kj-headless` does not. Putting format encoders behind JUCE would break the full API coverage invariant because headless CLI exports could not offer the same formats. JUCE also has no in-process MP3 encoder: its LAME helper spawns an external `lame` executable, which breaks self-contained distribution and deterministic behavior.

In addition, the WAV writer assumed a fixed header and exact final byte length known in advance, trimming the tail by shortening the finished staging file. Compressed formats cannot be trimmed by truncating bytes after encoding.

## Decision

### 1. Encoder libraries, pinning and licensing

KJ links the reference C encoder libraries directly into `kj_audio` as static targets via CMake `FetchContent`, pinned by release tag URL and SHA-256 hash in `cmake/KJAudioCodecs.cmake` (following the pattern of Lua in `cmake/KJScriptHost.cmake`). No command-line programs, examples, docs or external binaries are built or invoked at run time.

| Format | Library and pin | Build on GCC and MSVC | License beside KJ's AGPLv3 |
| --- | --- | --- | --- |
| WAV | Built-in `WaveWriter` | First-party C++20 | AGPLv3 |
| FLAC | Xiph `libFLAC` 1.5.0 (`xiph/flac` tag `1.5.0`) | CMake static library (`FLAC::FLAC`), programs, C++ wrapper, Ogg container, examples, docs and multithreading disabled | BSD-3-Clause (`COPYING.Xiph`), compatible with AGPLv3; notice copied to `licenses/xiph/` |
| OGG Vorbis | Xiph `libogg` 1.3.6 (`xiph/ogg` tag `v1.3.6`) and `libvorbis` 1.3.7 (`xiph/vorbis` tag `v1.3.7`) | `libogg` via upstream CMake (`Ogg::ogg`); `libvorbis` compiled as static `kj_vorbis` from its 22 library C files (upstream `CMakeLists.txt` removed at fetch time because it predates CMake 3.5) | BSD-3-Clause (`COPYING` for each), compatible with AGPLv3; notices copied to `licenses/xiph/` |
| MP3 (second PR) | `libmp3lame` (planned, LGPL-2.0-or-later) | Static C library compiled on GCC and MSVC without the CLI frontend; if reliable dual-compiler compilation fails, FLAC and OGG remain shipped alone | LGPL-2.0-or-later, compatible with AGPLv3; requires preserving the LGPL notice and honoring relinking/source terms |

JUCE wraps its own bundled copies of FLAC and Ogg Vorbis inside `juce::FlacNamespace` and `juce::OggVorbisNamespace`, so C-linkage `libFLAC`, `libogg` and `libvorbis` symbols in `kj_audio` do not collide with `kj-desktop`.

### 2. Single-pass encoder interface and bounded tail hold-back

`export_wave` and `export_tracks` write through one internal interface (`AudioFileEncoder`) implemented for WAV, FLAC and OGG Vorbis (and later MP3).

The export pipeline never encodes twice. Because `TailFollower` only knows the final frame count once sound has faded below the silence threshold or the range ends, a bounded hold-back buffer (`BoundedTailSink`) retains stereo float frames after the last frame above the threshold:

- For `WaveTail::automatic`, `WaveTail::full` and `WaveTail::cut`, frames up to the guaranteed arrangement/range end (`tail.frames`) stream directly to the encoder; only post-end tail frames past the last audible sample are held back until sound resumes or the export ends.
- For `WaveTail::trim`, frames after the last audible sample plus the 250 ms hold are held back; if sound resumes, all held frames flush in chronological order before the new sounding block. If the quiet span exceeds the in-memory cap (4 MiB for a master mix; scaled down per file up to 16 MiB aggregate for separate tracks), the sink spills excess held frames to a temporary file inside the staging directory, which is deleted with the staging directory on completion, error or cancellation.
- At finalization, `TailFollower::finish()` computes the exact final frame count; any kept held frames up to that point are flushed to the encoder, trailing silence beyond it is discarded without ever reaching the encoder, and the encoder writes its final metadata/EOS packet.
- `StagedFile` supports variable-length sealing (`seal_variable()`), verifying the stream closed cleanly and wrote a non-zero file before flushing and atomic publication.

### 3. Determinism, peaks, size limits and measurements

- **Determinism:** Equal projects and settings produce byte-for-byte identical files. FLAC writes no timestamps or random metadata (`compression level 5`, fixed block size defaults); OGG Vorbis uses a fixed Ogg stream serial number (`0x4B4A4F47`) and empty vendor/user comments. WAV uses the existing fixed-seed `Dither` and produces identical bytes to previous versions.
- **Peaks above full scale:** Integer FLAC quantizes and clamps stereo float samples with the exact same `Dither` and symmetric scale (`32767.0` for 16-bit, `8388607.0` for 24-bit) as integer WAV, so decoded FLAC samples equal WAV samples bit-for-bit. OGG Vorbis encodes floating-point samples without integer clamping, so lossy decoders can overshoot 0 dBFS on hot mixes.
- **Measurements stage:** Peak, true peak, integrated loudness and pre-clamp over-range counts are measured on the rendered mix before encoding. Reports explicitly carry `"measurementsStage": "pre-encode"` (`WaveExportResult::measurements_stage`). `clipped_samples()` counts integer-clamped samples for integer WAV and integer FLAC, and returns `0` for `float32` WAV and lossy OGG Vorbis.
- **Size limits:** The 4 GiB RIFF size limit applies only to WAV. FLAC and OGG Vorbis remain bounded by the 7,200-second production duration limit and available free disk space in the destination directory (estimated conservatively for upfront staging space checks).

### 4. Public options across every surface

Existing operations are extended by addition rather than renamed, so existing callers and scripts continue to work unchanged and default to WAV:

| Surface | New options | Defaults and rules |
| --- | --- | --- |
| `WaveExportOptions` | `AudioFileFormat format` (`wav`, `flac`, `ogg`), `std::optional<int> quality` (`0..10`) | `format = wav`, `quality = nullopt` (6 for OGG, ~192 kbps) |
| `kj-headless render` | `--file-format wav\|flac\|ogg`, `--quality 0..10` | Existing `--format` stays `pcm16\|pcm24\|float32`; `--keep-both` and reports follow the file type |
| Live `export.wav` and `export.tracks` | Optional trailing `fileFormat` (`wav\|flac\|ogg`) and `quality` (`0..10`) | Proposed file name and track file extensions follow the file type (`.wav`, `.flac`, `.ogg`); `files.status` adds `fileFormat`, `quality` (when OGG) and `measurementsStage` |
| MCP `kj_export_wav` and `kj_export_tracks` | `file_format`, `quality` | Same defaults and validation; descriptions document every type and option |
| Desktop **Render** window | File type lamp bank (`WAV`, `FLAC`, `OGG`) in **Format**, OGG quality rotary with approximate kbps readout | Shows only options valid for the selected type, adjusts incompatible selections automatically, shows estimated size (`~`), remembers the choice in user preferences |

Unsupported combinations are refused with an error naming the allowed values:

- FLAC allows `pcm16` and `pcm24` (with optional `dither`); `float32` and `quality` are refused.
- OGG Vorbis allows `quality` in `0..10` (default `6`); non-default sample bit depth (`pcm24`, `float32`) and `dither` are refused.
- WAV refuses `quality`.

## Alternatives

- **Using JUCE's built-in FLAC/Vorbis writers:** Excluded because `kj-headless` does not link JUCE, violating the full API coverage invariant.
- **Adding new `export.audio` / `kj_export_audio` methods beside `export.wav`:** Rejected to avoid duplicating confirmation flows, MCP tools and tests while keeping full backward compatibility on `export.wav` and `export.tracks`.
- **Two-pass rendering or encoding (render to temp WAV, then transcode):** Rejected because it doubles disk I/O and encoding work and fails the single-pass requirement.

## Consequences

- Core builds fetch `libogg`, `libvorbis` and `libFLAC` alongside Lua, requiring a C compiler (`LANGUAGES C CXX` in `CMakeLists.txt`).
- Existing WAV exports across CLI, live, MCP and desktop produce the exact same bytes as before.
- Separate-track exports (`export_tracks`) share the same encoder and hold-back pipeline, so all stems keep the exact same start and length in WAV, FLAC or OGG Vorbis.
- Independent player playback across OS/media players remains an owner verification check.
