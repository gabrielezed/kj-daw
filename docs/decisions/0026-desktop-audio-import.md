# ADR-026 | Portable desktop audio import

[ADR-090](0090-one-copy-of-each-recording.md) replaces the media budget and the two copies described here.

Owner direction prioritizes full songs and additional formats. Keep project format 9, API 1 and existing audio routing. The old file, channel sample and duration ceilings excluded ordinary songs. Use a 2 GiB retained media budget across the process, counting encoded and decoded backing once per digest. Input and conversion buffers are transient and additional. Reject admissions beyond the budget before allocating the final sample buffer. This is resident playback. Revisit disk streaming for larger multitracks and background publication for long saves.

Keep JUCE readers at the desktop boundary. Pass checked local bytes to a converter on the existing import worker. For FLAC, MP3, Vorbis and AIFF, store the decoded signal as 32-bit float WAV without changing rate or channels. This costs storage but lets the standalone renderer reopen the same signal without JUCE or a system codec. The managed digest covers this WAV, so exact restoration requires the same conversion result or the managed object. Native PCM and float WAV keep their input bytes. Earlier builds can reject new sizes or encodings. Preserve originals.

Codec delay and padding may remain, especially with MP3. Do not remove leading silence heuristically. Review codec notices and MP3 distribution terms before shipping. Export stays WAV. Remote clients still receive no local file authority.
