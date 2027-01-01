#pragma once

#include <kj/assets.hpp>

#include <filesystem>
#include <optional>

namespace kj {

std::string sha256(std::span<const std::uint8_t>);
// The same digest without processor instructions, to check them against.
std::string sha256_portable(std::span<const std::uint8_t>);

// One recording to load, and what came of it.
struct AssetLoad {
    const AudioAssetMetadata* metadata;
    std::shared_ptr<const AudioAssetContent> content{};
    AssetAvailability issue{AssetAvailability::missing};
    std::optional<bool> to_disk{}; // Set by load_all, which decides for the whole session.
};

// What a converter did about the silence that a codec adds around the music.
struct CodecDelay {
    bool known{}; // False when the file does not state it. Then nothing was removed.
    std::uint64_t removed_start{}, removed_end{};
};
struct ConvertedAudio {
    std::vector<std::uint8_t> wave;
    std::optional<CodecDelay> delay{}; // Only for codecs that add some.
};
struct ImportedAudio {
    std::shared_ptr<const AudioAssetContent> content;
    std::optional<CodecDelay> delay{};
};

// The identity and layout of a WAV file, without decoding its samples. Throws what an import would throw.
AudioAssetMetadata inspect_wave(std::span<const std::uint8_t>);

class AssetMedia {
public:
    // The local client obtains explicit file selection before calling import.
    // The resulting handle grants access only to these validated bytes.
    static std::shared_ptr<const AudioAssetContent> import(const std::filesystem::path&);
    using Converter = ConvertedAudio (*)(std::span<const std::uint8_t>);
    static ImportedAudio import_converted(const std::filesystem::path&, Converter);
    static std::shared_ptr<const AudioAssetContent> load(const std::filesystem::path&,
                                                        const AudioAssetMetadata&);
    // Loads distinct recordings from the first folder that has them, a few at a time. Leaves the failures in the entries.
    static void load_all(std::span<AssetLoad>, std::span<const std::filesystem::path> folders);
    // Encodes rendered interleaved samples as a WAV asset, for example glued items. 24 bits take a quarter less space and
    // hold nothing above full scale.
    enum class Encoding { float32, pcm24 };
    static std::shared_ptr<const AudioAssetContent> create(unsigned rate, unsigned channels, std::span<const float> interleaved,
                                                           Encoding encoding = Encoding::float32);
private:
    friend class StagedAudioImport;
    static std::shared_ptr<const AudioAssetContent> admit(std::vector<std::uint8_t> bytes, const AudioAssetMetadata*, std::optional<bool> to_disk = {});
    static ImportedAudio read(const std::filesystem::path&, const AudioAssetMetadata*, Converter = nullptr, std::optional<bool> to_disk = {});
};

// Metadata gathered from a pinned file handle before musician confirmation or full decoding (ADR-046).
struct AudioFileProbe {
    std::filesystem::path absolute_path;
    std::uint64_t bytes{};
    std::string format;
};

// Holds an opened, symlink-free regular audio file from pre-confirmation inspection through decode.
// Refuses a recording that a project cannot hold, naming the one value that is wrong.
void require_audio_layout(unsigned channels, double rate, ErrorCode code);

class StagedAudioImport {
public:
    static StagedAudioImport inspect(const std::filesystem::path& file,
                                     bool require_absolute = true,
                                     bool allow_desktop_formats = false);
    StagedAudioImport();
    ~StagedAudioImport();
    StagedAudioImport(StagedAudioImport&&) noexcept;
    StagedAudioImport& operator=(StagedAudioImport&&) noexcept;
    StagedAudioImport(const StagedAudioImport&) = delete;
    StagedAudioImport& operator=(const StagedAudioImport&) = delete;

    const AudioFileProbe& info() const;
    std::vector<std::uint8_t> read() const; // The whole file. It stays open.
    // With a digest, refuses a file with other bytes.
    ImportedAudio admit(AssetMedia::Converter convert = nullptr, std::string_view digest = {});
    void release() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kj
