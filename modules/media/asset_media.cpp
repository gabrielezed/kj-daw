#include <kj/asset_media.hpp>
#include <kj/project_file.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <mutex>
#include <ranges>
#include <span>
#include <string_view>

namespace kj {
namespace {

using Bytes = std::span<const std::uint8_t>;

std::uint32_t little(Bytes bytes) {
    std::uint32_t result{};
    for (const auto byte : std::views::reverse(bytes)) result = (result << 8) | byte;
    return result;
}

bool tag(Bytes bytes, std::string_view name) {
    return std::ranges::equal(bytes.first(4), name);
}

struct Wave {
    unsigned rate, channels, width;
    Bytes data;
    bool floating;
};

Wave inspect(Bytes bytes) {
    if (bytes.size() < 12 || !tag(bytes, "RIFF") || !tag(bytes.subspan(8), "WAVE"))
        throw Error(ErrorCode::format, "Expected a little-endian RIFF/WAVE PCM file");
    if (little(bytes.subspan(4, 4)) != bytes.size() - 8)
        throw Error(ErrorCode::format, "WAV container length does not match the file");
    Bytes format, samples;
    for (auto remaining = bytes.subspan(12); !remaining.empty();) {
        if (remaining.size() < 8) throw Error(ErrorCode::format, "Truncated WAV chunk header");
        const auto size = little(remaining.subspan(4, 4));
        if (size > remaining.size() - 8 || remaining.size() - 8 - size < (size & 1u))
            throw Error(ErrorCode::format, "Truncated WAV chunk");
        const auto data = remaining.subspan(8, size);
        if (tag(remaining, "fmt ")) {
            if (!format.empty() || size < 16) throw Error(ErrorCode::format, "Invalid WAV format chunk");
            format = data;
        } else if (tag(remaining, "data")) {
            if (!samples.empty() || size == 0) throw Error(ErrorCode::format, "Invalid WAV data chunk");
            samples = data;
        }
        remaining = remaining.subspan(8 + size + (size & 1u));
    }
    if (format.empty() || samples.empty()) throw Error(ErrorCode::format, "Missing WAV format or sample data");

    const auto encoding = little(format.first(2));
    const auto channels = little(format.subspan(2, 2));
    const auto rate = little(format.subspan(4, 4));
    const auto bytes_per_second = little(format.subspan(8, 4));
    const auto alignment = little(format.subspan(12, 2));
    const auto bits = little(format.subspan(14, 2));
    const bool floating = encoding == 3 || (encoding == 0xfffe && format.size() == 40 && format[24] == 3);
    if (floating && bits != 32) throw Error(ErrorCode::format, "Expected 32-bit IEEE float WAV");
    if (encoding == 0xfffe) {
        const std::array<std::uint8_t, 16> pcm{
            static_cast<std::uint8_t>(floating ? 3 : 1), 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71,
        };
        if (format.size() != 40 || little(format.subspan(16, 2)) != 22 ||
            little(format.subspan(18, 2)) != bits || !std::ranges::equal(format.subspan(24), pcm))
            throw Error(ErrorCode::format, "Unsupported extensible WAV encoding");
        const auto mask = little(format.subspan(20, 4));
        if (mask != 0 && !((channels == 1 && mask == 4) || (channels == 2 && mask == 3)))
            throw Error(ErrorCode::format, "Unsupported WAV channel layout");
    } else if ((encoding != 1 && !floating) || (format.size() != 16 &&
               (format.size() != 18 || little(format.subspan(16, 2)) != 0))) {
        throw Error(ErrorCode::format, "Unsupported WAV encoding. Select PCM or 32-bit float.");
    }
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32)
        throw Error(ErrorCode::format, "Unsupported PCM sample width");
    if (rate < min_audio_asset_rate || rate > max_audio_asset_rate ||
        channels == 0 || channels > max_audio_asset_channels)
        throw Error(ErrorCode::limit, "WAV channel count or sample rate exceeds its limits");
    const auto width = bits / 8;
    if (alignment != channels * width || bytes_per_second != rate * alignment ||
        samples.size() % alignment != 0)
        throw Error(ErrorCode::format, "Inconsistent WAV frame sizes");
    return {rate, channels, width, samples, floating};
}

std::vector<float> decode(const Wave& wave) {
    std::vector<float> result(wave.data.size() / wave.width);
    const auto half = std::uint64_t{1} << (8 * wave.width - 1);
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto word = little(wave.data.subspan(i * wave.width, wave.width));
        if (wave.floating) {
            result[i] = std::bit_cast<float>(word);
            if (!std::isfinite(result[i]) || std::abs(result[i]) > 64.0f)
                throw Error(ErrorCode::format, "Invalid floating-point audio sample");
            continue;
        }
        const auto sample = wave.width == 1
            ? static_cast<std::int64_t>(word) - 128
            : static_cast<std::int64_t>(word) - (word >= half ? static_cast<std::int64_t>(2 * half) : 0);
        result[i] = static_cast<float>(static_cast<double>(sample) / static_cast<double>(half));
    }
    return result;
}

std::mutex media_mutex;
std::map<std::string, std::weak_ptr<const AudioAssetContent>> retained;

} // namespace

std::shared_ptr<const AudioAssetContent> AssetMedia::admit(std::vector<std::uint8_t> bytes,
                                                           const AudioAssetMetadata* expected) {
    const auto wave = inspect(bytes);
    AudioAssetMetadata metadata{sha256(bytes), "audio/wav", bytes.size(), wave.rate, wave.channels,
                               wave.data.size() / (wave.width * wave.channels)};
    validate_audio_asset_metadata(metadata);
    if (expected && metadata != *expected)
        throw Error(ErrorCode::format, "Media does not match the expected immutable audio object");
    if (const auto found = retained.find(metadata.digest); found != retained.end())
        if (auto content = found->second.lock()) return content;

    std::uint64_t total = bytes.size() + wave.data.size() / wave.width * sizeof(float) + sizeof(AudioAssetContent);
    for (auto entry = retained.begin(); entry != retained.end();) {
        if (const auto content = entry->second.lock()) {
            total += content->encoded().size() + content->samples().size_bytes() + sizeof(AudioAssetContent);
            ++entry;
        } else {
            entry = retained.erase(entry);
        }
    }
    if (total > retained_audio_asset_bytes) throw Error(ErrorCode::limit, "Audio memory budget exhausted (2 GiB including history)");
    auto samples = decode(wave);
    const auto digest = metadata.digest;
    auto content = std::shared_ptr<const AudioAssetContent>(
        new AudioAssetContent(std::move(metadata), std::move(bytes), std::move(samples)));
    retained[digest] = content;
    return content;
}

std::shared_ptr<const AudioAssetContent> AssetMedia::create(unsigned rate, unsigned channels,
                                                            std::span<const float> interleaved) try {
    if (channels == 0 || channels > max_audio_asset_channels || interleaved.empty() || interleaved.size() % channels)
        throw Error(ErrorCode::invalid, "Rendered audio has no frames or an invalid channel count");
    const auto data = interleaved.size() * sizeof(float);
    if (data > max_audio_asset_bytes - 44) throw Error(ErrorCode::limit, "Rendered audio exceeds the asset size limit");
    std::vector<std::uint8_t> bytes;
    bytes.reserve(44 + data);
    const auto put = [&](std::uint32_t value, unsigned width) {
        for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    const auto text = [&](std::string_view word) { bytes.insert(bytes.end(), word.begin(), word.end()); };
    text("RIFF"); put(static_cast<std::uint32_t>(36 + data), 4); text("WAVE");
    text("fmt "); put(16, 4); put(3, 2); put(channels, 2); put(rate, 4); put(rate * channels * 4, 4); put(channels * 4, 2); put(32, 2);
    text("data"); put(static_cast<std::uint32_t>(data), 4);
    for (const auto sample : interleaved) put(std::bit_cast<std::uint32_t>(std::clamp(sample, -64.0f, 64.0f)), 4);
    std::lock_guard lock(media_mutex);
    return admit(std::move(bytes), nullptr);
} catch (const std::bad_alloc&) {
    throw Error(ErrorCode::limit, "Insufficient memory to render audio");
}

std::shared_ptr<const AudioAssetContent> AssetMedia::import(const std::filesystem::path& file) {
    return read(file, nullptr);
}

std::shared_ptr<const AudioAssetContent> AssetMedia::import_converted(const std::filesystem::path& file,
                                                                      Converter convert) {
    return read(file, nullptr, convert);
}

std::shared_ptr<const AudioAssetContent> AssetMedia::load(const std::filesystem::path& file,
                                                          const AudioAssetMetadata& expected) {
    return read(file, &expected);
}

std::shared_ptr<const AudioAssetContent> AssetMedia::read(const std::filesystem::path& file,
                                                          const AudioAssetMetadata* expected, Converter convert) try {
    std::unique_lock lock(media_mutex, std::defer_lock);
    if (expected) lock.lock();
    else if (!lock.try_lock()) throw Error(ErrorCode::conflict, "Another media import or inspection is active");
    auto bytes = [&] {
        try {
            return read_local_file(file, expected ? static_cast<std::size_t>(expected->bytes) : max_audio_asset_bytes);
        } catch (const Error& error) {
            if (expected && error.code == ErrorCode::limit)
                throw Error(ErrorCode::format, "Managed audio object has an unexpected length");
            throw;
        }
    }();
    if (expected && bytes.size() != expected->bytes)
        throw Error(ErrorCode::format, "Managed audio object has an unexpected length");
    if (convert) bytes = convert(bytes);
    return admit(std::move(bytes), expected);
} catch (const std::bad_alloc&) {
    throw Error(ErrorCode::limit, "Insufficient memory to import audio");
} catch (const std::filesystem::filesystem_error& error) {
    throw Error(ErrorCode::io, "Cannot access audio media: " + error.code().message());
}

namespace {
std::string detect_audio_format(Bytes header, std::uint64_t total_size, bool allow_desktop_formats) {
    if (total_size == 0 || header.size() < 4)
        throw Error(ErrorCode::format, "Unsupported or unrecognized audio file format");
    if (header.size() >= 12 && tag(header, "RIFF") && tag(header.subspan(8), "WAVE")) {
        if (static_cast<std::uint64_t>(little(header.subspan(4, 4))) + 8 != total_size)
            throw Error(ErrorCode::format, "WAV container length does not match the file");
        return "WAV";
    }
    if (allow_desktop_formats) {
        if (tag(header, "fLaC")) return "FLAC";
        if (tag(header, "OggS")) return "Ogg Vorbis";
        if (header.size() >= 12 && tag(header, "FORM") &&
            (tag(header.subspan(8), "AIFF") || tag(header.subspan(8), "AIFC")))
            return "AIFF";
        if (header.size() >= 10 && header[0] == 'I' && header[1] == 'D' && header[2] == '3' &&
            header[3] < 0xff && header[4] < 0xff &&
            (header[6] & 0x80u) == 0 && (header[7] & 0x80u) == 0 &&
            (header[8] & 0x80u) == 0 && (header[9] & 0x80u) == 0)
            return "MP3";
        if (header.size() >= 4 && header[0] == 0xff && (header[1] & 0xe0u) == 0xe0u &&
            ((header[1] >> 3) & 3u) != 1u && ((header[1] >> 1) & 3u) != 0u &&
            ((header[2] >> 4) & 0xfu) != 0xfu && ((header[2] >> 2) & 3u) != 3u)
            return "MP3";
    }
    throw Error(ErrorCode::format, "Unsupported or unrecognized audio file format");
}
} // namespace

struct StagedAudioImport::Impl {
    LocalMediaFile file;
    AudioFileProbe probe;
};

StagedAudioImport::StagedAudioImport() = default;
StagedAudioImport::~StagedAudioImport() = default;
StagedAudioImport::StagedAudioImport(StagedAudioImport&&) noexcept = default;
StagedAudioImport& StagedAudioImport::operator=(StagedAudioImport&&) noexcept = default;

StagedAudioImport StagedAudioImport::inspect(const std::filesystem::path& file,
                                             bool require_absolute,
                                             bool allow_desktop_formats) try {
    auto opened = LocalMediaFile::open(file, max_audio_asset_bytes, require_absolute);
    if (opened.size() == 0) throw Error(ErrorCode::format, "Audio file is empty");
    const auto header = opened.peek(64);
    auto format = detect_audio_format(header, opened.size(), allow_desktop_formats);
    auto impl = std::make_unique<Impl>();
    impl->probe = AudioFileProbe{opened.path(), opened.size(), std::move(format)};
    impl->file = std::move(opened);
    StagedAudioImport staged;
    staged.impl_ = std::move(impl);
    return staged;
} catch (const std::filesystem::filesystem_error& error) {
    throw Error(ErrorCode::io, "Cannot access audio media: " + error.code().message());
}

const AudioFileProbe& StagedAudioImport::info() const {
    if (!impl_) throw Error(ErrorCode::io, "No staged audio import is open");
    return impl_->probe;
}

void StagedAudioImport::release() noexcept { impl_.reset(); }

std::shared_ptr<const AudioAssetContent> StagedAudioImport::admit(AssetMedia::Converter convert) try {
    if (!impl_ || !impl_->file) throw Error(ErrorCode::io, "No staged audio import is open");
    std::unique_lock lock(media_mutex, std::defer_lock);
    if (!lock.try_lock()) throw Error(ErrorCode::conflict, "Another media import or inspection is active");
    auto bytes = impl_->file.read_all();
    const auto format = impl_->probe.format;
    impl_->file.close();
    if (format != "WAV") {
        if (!convert) throw Error(ErrorCode::format, "Audio format requires a converter");
        bytes = convert(bytes);
    }
    return AssetMedia::admit(std::move(bytes), nullptr);
} catch (const std::bad_alloc&) {
    throw Error(ErrorCode::limit, "Insufficient memory to import audio");
} catch (const std::filesystem::filesystem_error& error) {
    throw Error(ErrorCode::io, "Cannot access audio media: " + error.code().message());
}

} // namespace kj
