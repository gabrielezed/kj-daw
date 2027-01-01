#pragma once

#include <kj/asset_media.hpp>
#include <kj/mp3_gapless.hpp>
#include <kj/sample_library.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <bit>
#include <cmath>

namespace kj::ui::audio_import {

// Keep the portable project readable by the desktop-independent renderer.
// Conversion runs on the import worker, over bytes from the checked local reader.
// An MP3 loses the silence that its encoder declares. Without a declaration nothing is guessed.
inline ConvertedAudio convert(std::span<const std::uint8_t> bytes, bool trim) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::make_unique<juce::MemoryInputStream>(bytes.data(), bytes.size(), false)));
    if (!reader) throw Error(ErrorCode::format, "Cannot decode this audio file. Choose another WAV, FLAC, MP3, OGG, AIFF or AIF file.");
    const auto channels = reader->numChannels;
    const bool mp3 = reader->getFormatName() == juce::MP3AudioFormat().getFormatName();
    const auto extent = mp3 && trim ? mp3_extent(bytes) : std::nullopt;
    const auto first = extent ? static_cast<juce::int64>(extent->start) : 0;
    const auto frames = extent ? static_cast<juce::int64>(extent->frames) : reader->lengthInSamples;
    const auto rate = reader->sampleRate;
    require_audio_layout(channels, rate, ErrorCode::format);
    if (frames <= 0) throw Error(ErrorCode::format, "The file holds no audio frames. Choose a file containing audio.");
    if (const auto most = (max_audio_asset_bytes - 44) / (4 * channels); static_cast<std::uint64_t>(frames) > most)
        throw Error(ErrorCode::limit, std::to_string(frames) + " frames, at most " + std::to_string(most) +
                                          ". One recording can take 2 GiB once decoded");

    const auto size = static_cast<std::uint32_t>(frames * channels * 4);
    std::vector<std::uint8_t> wave;
    wave.reserve(44 + size);
    auto tag = [&](std::string_view text) { wave.insert(wave.end(), text.begin(), text.end()); };
    auto write = [&](std::uint32_t value, unsigned width = 4) {
        for (unsigned i = 0; i < width; ++i) wave.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    tag("RIFF"); write(36 + size); tag("WAVEfmt "); write(16); write(3, 2); write(channels, 2);
    write(static_cast<unsigned>(rate)); write(static_cast<unsigned>(rate) * channels * 4);
    write(channels * 4, 2); write(32, 2); tag("data"); write(size);

    constexpr int block = 8192;
    juce::AudioBuffer<float> buffer(static_cast<int>(channels), block);
    for (juce::int64 start = 0; start < frames; start += block) {
        const auto count = static_cast<int>(std::min<juce::int64>(block, frames - start));
        if (!reader->read(buffer.getArrayOfWritePointers(), static_cast<int>(channels), first + start, count))
            throw Error(ErrorCode::format, "Audio decoding failed. Choose another audio file.");
        for (int i = 0; i < count; ++i)
            for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
                write(std::bit_cast<std::uint32_t>(buffer.getSample(channel, i)));
    }
    ConvertedAudio result{std::move(wave)};
    if (extent) result.delay = CodecDelay{true, extent->start, extent->decoded - std::min(extent->decoded, extent->start + extent->frames)};
    else if (mp3) result.delay = CodecDelay{};
    return result;
}

inline ConvertedAudio convert(std::span<const std::uint8_t> bytes) { return convert(bytes, true); }
// As imports did before they removed the codec's silence. Restores the recordings of those projects.
inline ConvertedAudio convert_whole(std::span<const std::uint8_t> bytes) { return convert(bytes, false); }

// What convert would make of the file, without decoding it.
inline SoundFacts inspect(std::span<const std::uint8_t> bytes) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::make_unique<juce::MemoryInputStream>(bytes.data(), bytes.size(), false)));
    if (!reader) throw Error(ErrorCode::format, "Cannot decode this audio file. Choose another WAV, FLAC, MP3, OGG, AIFF or AIF file.");
    require_audio_layout(reader->numChannels, reader->sampleRate, ErrorCode::format);
    const auto extent = reader->getFormatName() == juce::MP3AudioFormat().getFormatName() ? mp3_extent(bytes) : std::nullopt;
    const auto frames = extent ? static_cast<std::uint64_t>(extent->frames) : static_cast<std::uint64_t>(std::max<juce::int64>(0, reader->lengthInSamples));
    if (!frames) throw Error(ErrorCode::format, "The file holds no audio frames. Choose a file containing audio.");
    return {static_cast<unsigned>(reader->sampleRate), reader->numChannels, frames};
}

inline const juce::String filter = "*.wav;*.wave;*.flac;*.mp3;*.ogg;*.aif;*.aiff";

inline bool supported(const juce::String& name) {
    for (const auto& pattern : juce::StringArray::fromTokens(filter, ";", ""))
        if (name.matchesWildcard(pattern, true)) return true;
    return false;
}

inline ImportedAudio read(const std::filesystem::path& path, AssetMedia::Converter converter = convert) {
    // The content decides, because collections hold AIFF files that are named .wav.
    const bool wave = StagedAudioImport::inspect(path, false, true).info().format == "WAV";
    return wave ? ImportedAudio{AssetMedia::import(path)} : AssetMedia::import_converted(path, converter);
}

} // namespace kj::ui::audio_import
