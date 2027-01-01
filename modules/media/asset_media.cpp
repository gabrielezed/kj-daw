#include <kj/asset_media.hpp>
#include <kj/memory_budget.hpp>
#include <kj/project_file.hpp>
#include <kj/scratch_file.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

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
    } else if (encoding != 1 && !floating) {
        // Bytes after the first 16 mean nothing for these encodings, and recorders write various ones.
        throw Error(ErrorCode::format, "Unsupported WAV encoding. Select PCM or 32-bit float.");
    }
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32)
        throw Error(ErrorCode::format, "Unsupported PCM sample width");
    require_audio_layout(channels, rate, ErrorCode::limit);
    const auto width = bits / 8;
    if (alignment != channels * width || bytes_per_second != rate * alignment ||
        samples.size() % alignment != 0)
        throw Error(ErrorCode::format, "Inconsistent WAV frame sizes");
    return {rate, channels, width, samples, floating};
}

template<unsigned Width>
std::uint32_t word_at(const std::uint8_t* at) {
    std::uint32_t result{};
    for (unsigned i = 0; i < Width; ++i) result |= std::uint32_t{at[i]} << (8 * i);
    return result;
}

template<unsigned Width>
void decode_integers(Bytes data, std::span<float> out) {
    constexpr auto shift = 32 - 8 * Width;
    constexpr auto half = static_cast<double>(std::uint64_t{1} << (8 * Width - 1));
    for (std::size_t i = 0; i < out.size(); ++i) {
        const auto word = word_at<Width>(data.data() + i * Width);
        // Eight-bit samples are unsigned. The others are sign-extended from their own width.
        const auto sample = Width == 1 ? static_cast<std::int32_t>(word) - 128 : static_cast<std::int32_t>(word << shift) >> shift;
        out[i] = static_cast<float>(sample / half);
    }
}

// `data` is a part of the samples of `wave`.
void decode(const Wave& wave, Bytes data, std::span<float> result) {
    if (wave.floating) {
        for (std::size_t i = 0; i < result.size(); ++i) {
            result[i] = std::bit_cast<float>(word_at<4>(data.data() + 4 * i));
            if (!std::isfinite(result[i]) || std::abs(result[i]) > 64.0f)
                throw Error(ErrorCode::format, "Invalid floating-point audio sample");
        }
        return;
    }
    switch (wave.width) {
    case 1: decode_integers<1>(data, result); break;
    case 2: decode_integers<2>(data, result); break;
    case 3: decode_integers<3>(data, result); break;
    default: decode_integers<4>(data, result); break;
    }
}

// Decoded samples in a temporary file (ADR-130).
class StoredSamples final : public AudioSampleStore {
public:
    explicit StoredSamples(const Wave& wave) : count_(wave.data.size() / wave.width), file_(count_ * sizeof(float)) {
        std::vector<float> part(std::min(count_, std::size_t{256} * 1024));
        for (std::size_t at = 0; at < count_;) {
            const auto samples = std::span(part).first(std::min(part.size(), count_ - at));
            decode(wave, wave.data.subspan(at * wave.width, samples.size() * wave.width), samples);
            file_.append(std::as_bytes(samples));
            at += samples.size();
        }
        file_.seal();
    }
    std::span<const float> samples() const noexcept override {
        return {reinterpret_cast<const float*>(file_.bytes().data()), count_};
    }
    bool read(std::uint64_t first, std::span<float> out) const noexcept override {
        return first <= count_ && out.size() <= count_ - first && file_.read(first * sizeof(float), std::as_writable_bytes(out));
    }

private:
    std::size_t count_;
    ScratchFile file_;
};

// Floats keep every sample of up to 24 bits exactly, so the file can drop its own copy of them.
bool samples_rebuild_file(const Wave& wave) { return wave.floating || wave.width <= 3; }

AudioAssetFile without_samples(std::vector<std::uint8_t> bytes, const Wave& wave) {
    if (!samples_rebuild_file(wave)) return {std::move(bytes)};
    const auto at = static_cast<std::size_t>(wave.data.data() - bytes.data());
    const auto odd = wave.data.size() % 2;
    const auto after = at + wave.data.size() + odd;
    AudioAssetFile file{{}, at, wave.width, wave.floating, odd ? bytes[after - 1] : std::uint8_t{}};
    file.container.reserve(at + bytes.size() - after);
    file.container.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(at));
    std::ranges::fill(std::span(file.container).last(4), std::uint8_t{});
    file.container.insert(file.container.end(), bytes.begin() + static_cast<std::ptrdiff_t>(after), bytes.end());
    return file;
}

std::mutex import_mutex; // One import at a time. Loading audio that is already known does not take it: a project, a library sound.
std::mutex media_mutex;  // Guards the two below.
std::map<std::string, std::weak_ptr<const AudioAssetContent>> retained;
std::mutex large_mutex;  // One long recording at a time, because its whole file is in memory while it is read.
constexpr std::uint64_t large_file = std::uint64_t{256} * 1024 * 1024;
std::uint64_t reserved{}; // Memory promised to recordings that other threads are decoding.

std::shared_ptr<const AudioAssetContent> find_retained(const std::string& digest) {
    const auto found = retained.find(digest);
    return found == retained.end() ? nullptr : found->second.lock();
}

struct Reservation {
    explicit Reservation(std::uint64_t amount) : bytes(amount) { reserved += bytes; } // Under the lock.
    ~Reservation() {
        std::lock_guard lock(media_mutex);
        reserved -= bytes;
    }
    Reservation(const Reservation&) = delete;
    Reservation& operator=(const Reservation&) = delete;
    std::uint64_t bytes;
};

AudioAssetMetadata describe(Bytes bytes, const Wave& wave) {
    AudioAssetMetadata metadata{sha256(bytes), "audio/wav", bytes.size(), wave.rate, wave.channels,
                               wave.data.size() / (wave.width * wave.channels)};
    validate_audio_asset_metadata(metadata);
    return metadata;
}

} // namespace

AudioAssetMetadata inspect_wave(std::span<const std::uint8_t> bytes) { return describe(bytes, inspect(bytes)); }

std::shared_ptr<const AudioAssetContent> AssetMedia::admit(std::vector<std::uint8_t> bytes,
                                                           const AudioAssetMetadata* expected, std::optional<bool> planned) {
    const auto wave = inspect(bytes);
    auto metadata = describe(bytes, wave);
    if (expected && metadata != *expected)
        throw Error(ErrorCode::format, "Media does not match the expected immutable audio object");

    std::optional<Reservation> reservation;
    bool to_disk{};
    {
        std::lock_guard lock(media_mutex);
        if (auto content = find_retained(metadata.digest)) return content;
        auto used = reserved;
        for (auto entry = retained.begin(); entry != retained.end();) {
            if (const auto content = entry->second.lock()) {
                used += content->memory_bytes();
                ++entry;
            } else {
                entry = retained.erase(entry);
            }
        }
        auto needed = audio_asset_memory(metadata) +
            (samples_rebuild_file(wave) ? bytes.size() - wave.data.size() : bytes.size());
        auto budget = audio_memory_budget();
        const auto past = budget + budget / 4;
        // A session plans which recordings stay in memory. They may go past the budget by a quarter, so that the plan holds
        // whichever of them loads first.
        const auto room = planned ? past : budget;
        to_disk = planned.value_or(false) || used > room || needed > room - used;
        // From the disk, only the peak cache and the rest of the file stay in memory. They may go past the budget too,
        // because it is full when recordings go there.
        if (to_disk) needed -= metadata.frames * metadata.channels * sizeof(float);
        budget = past;
        if (used > budget || needed > budget - used)
            throw Error(ErrorCode::limit, "This recording needs " + memory_text(needed) + " of memory and " +
                        memory_text(used < budget ? budget - used : 0) + " of the " + memory_text(budget) +
                        " for recordings and their history are free");
        reservation.emplace(needed);
    }
    std::vector<float> samples;
    std::unique_ptr<const AudioSampleStore> store;
    if (to_disk) store = std::make_unique<StoredSamples>(wave);
    else {
        samples.resize(wave.data.size() / wave.width);
        decode(wave, wave.data, samples);
    }
    const auto digest = metadata.digest;
    auto file = without_samples(std::move(bytes), wave);
    auto content = std::shared_ptr<const AudioAssetContent>(
        new AudioAssetContent(std::move(metadata), std::move(file), std::move(samples), std::move(store)));
    std::lock_guard lock(media_mutex);
    reserved -= std::exchange(reservation->bytes, 0); // From here the retained content counts instead.
    if (auto other = find_retained(digest)) return other; // Another thread was faster.
    retained[digest] = content;
    return content;
}

std::shared_ptr<const AudioAssetContent> AssetMedia::create(unsigned rate, unsigned channels,
                                                            std::span<const float> interleaved, Encoding encoding) try {
    if (channels == 0 || channels > max_audio_asset_channels || interleaved.empty() || interleaved.size() % channels)
        throw Error(ErrorCode::invalid, "Rendered audio has no frames or an invalid channel count");
    const bool pcm = encoding == Encoding::pcm24;
    const unsigned width = pcm ? 3 : 4;
    const auto data = interleaved.size() * width, padded = data + data % 2;
    if (padded > max_audio_asset_bytes - 44) throw Error(ErrorCode::limit, "Rendered audio exceeds the asset size limit");
    std::vector<std::uint8_t> bytes;
    bytes.reserve(44 + padded);
    const auto put = [&](std::uint32_t value, unsigned count) {
        for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    const auto text = [&](std::string_view word) { bytes.insert(bytes.end(), word.begin(), word.end()); };
    text("RIFF"); put(static_cast<std::uint32_t>(36 + padded), 4); text("WAVE");
    text("fmt "); put(16, 4); put(pcm ? 1 : 3, 2); put(channels, 2); put(rate, 4); put(rate * channels * width, 4); put(channels * width, 2); put(8 * width, 2);
    text("data"); put(static_cast<std::uint32_t>(data), 4);
    for (const auto sample : interleaved) {
        if (pcm) put(static_cast<std::uint32_t>(std::lround(std::clamp(static_cast<double>(sample) * 8'388'608, -8'388'608.0, 8'388'607.0))), 3);
        else put(std::bit_cast<std::uint32_t>(std::clamp(sample, -64.0f, 64.0f)), 4);
    }
    if (padded > data) bytes.push_back(0);
    return admit(std::move(bytes), nullptr);
} catch (const std::bad_alloc&) {
    throw Error(ErrorCode::limit, "Insufficient memory to render audio");
}

std::shared_ptr<const AudioAssetContent> AssetMedia::import(const std::filesystem::path& file) {
    return read(file, nullptr).content;
}

void require_audio_layout(unsigned channels, double rate, ErrorCode code) {
    if (channels == 0 || channels > max_audio_asset_channels)
        throw Error(code, std::to_string(channels) + " channels, at most " + std::to_string(max_audio_asset_channels));
    // A rate that is not a whole number keeps its first decimals, so that the message does not show an allowed value.
    const bool whole = std::floor(rate) == rate;
    if (!(rate >= min_audio_asset_rate && rate <= max_audio_asset_rate && whole))
        throw Error(code, "Sample rate " + (whole ? std::to_string(static_cast<long long>(rate)) : std::to_string(rate)) + " Hz, expected a whole number from " +
                              std::to_string(min_audio_asset_rate) + " to " + std::to_string(max_audio_asset_rate));
}

ImportedAudio AssetMedia::import_converted(const std::filesystem::path& file, Converter convert) {
    return read(file, nullptr, convert);
}

std::shared_ptr<const AudioAssetContent> AssetMedia::load(const std::filesystem::path& file,
                                                          const AudioAssetMetadata& expected) {
    return read(file, &expected).content;
}

void AssetMedia::load_all(std::span<AssetLoad> assets, std::span<const std::filesystem::path> folders) {
    // Decided in order before loading, so that a session over the budget always keeps the same recordings in
    // memory. The others play from the disk.
    std::uint64_t needed{};
    std::vector<AssetLoad*> queue;
    for (auto& asset : assets) {
        const auto memory = audio_asset_memory(*asset.metadata);
        const bool to_disk = needed + memory > audio_memory_budget();
        asset.to_disk = to_disk;
        if (!to_disk) needed += memory;
        queue.push_back(&asset);
    }
    const auto load_one = [&](AssetLoad& asset) {
        for (const auto& folder : folders) {
            try {
                asset.content = read(folder / asset.metadata->digest, asset.metadata, nullptr, asset.to_disk).content;
                asset.issue = AssetAvailability::available;
                return;
            } catch (const Error& error) {
                // A damaged object in one folder says more than its absence from another.
                if (error.code != ErrorCode::missing)
                    asset.issue = error.code == ErrorCode::limit ? AssetAvailability::resource_limit : AssetAvailability::corrupt;
            }
        }
    };
    // Reading, hashing and decoding are independent for each recording. Few threads bound the files held at once.
    std::atomic<std::size_t> next{};
    std::mutex failure_mutex;
    std::exception_ptr failure;
    const auto work = [&]() noexcept {
        try {
            for (std::size_t i; (i = next++) < queue.size();) load_one(*queue[i]);
        } catch (...) {
            std::lock_guard lock(failure_mutex);
            failure = std::current_exception();
            next = queue.size();
        }
    };
    {
        std::vector<std::jthread> helpers;
        const auto threads = std::min<std::size_t>({std::max(1u, std::thread::hardware_concurrency()), 4, queue.size()});
        for (std::size_t i = 1; i < threads; ++i) {
            try {
                helpers.emplace_back(work);
            } catch (const std::system_error&) {
                break; // This thread does the rest.
            }
        }
        work();
    }
    if (failure) std::rethrow_exception(failure);
}

ImportedAudio AssetMedia::read(const std::filesystem::path& file, const AudioAssetMetadata* expected, Converter convert, std::optional<bool> to_disk) try {
    std::unique_lock lock(import_mutex, std::defer_lock);
    if (!expected && !lock.try_lock()) throw Error(ErrorCode::conflict, "Another media import or inspection is active");
    std::unique_lock large(large_mutex, std::defer_lock);
    if (expected && expected->bytes > large_file) large.lock();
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
    if (!convert) return {admit(std::move(bytes), expected, to_disk)};
    auto converted = convert(bytes);
    bytes = {};
    return {admit(std::move(converted.wave), expected), converted.delay};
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

std::vector<std::uint8_t> StagedAudioImport::read() const {
    if (!impl_ || !impl_->file) throw Error(ErrorCode::io, "No staged audio import is open");
    return impl_->file.read_all();
}

ImportedAudio StagedAudioImport::admit(AssetMedia::Converter convert, std::string_view digest) try {
    if (!impl_ || !impl_->file) throw Error(ErrorCode::io, "No staged audio import is open");
    std::unique_lock lock(import_mutex, std::defer_lock);
    // The library reads its sounds while a worker analyzes others. Waiting or refusing here would stop the musician.
    if (digest.empty() && !lock.try_lock()) throw Error(ErrorCode::conflict, "Another media import or inspection is active");
    auto bytes = impl_->file.read_all();
    const auto format = impl_->probe.format;
    impl_->file.close();
    if (!digest.empty() && sha256(bytes) != digest)
        throw Error(ErrorCode::conflict, "The file changed since it was indexed");
    if (format == "WAV") return {AssetMedia::admit(std::move(bytes), nullptr)};
    if (!convert) throw Error(ErrorCode::format, "Audio format requires a converter");
    auto converted = convert(bytes);
    bytes = {};
    return {AssetMedia::admit(std::move(converted.wave), nullptr), converted.delay};
} catch (const std::bad_alloc&) {
    throw Error(ErrorCode::limit, "Insufficient memory to import audio");
} catch (const std::filesystem::filesystem_error& error) {
    throw Error(ErrorCode::io, "Cannot access audio media: " + error.code().message());
}

} // namespace kj
