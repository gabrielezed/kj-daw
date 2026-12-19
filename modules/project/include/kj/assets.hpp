#pragma once

#include <kj/foundation.hpp>

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace kj {

inline constexpr std::size_t max_audio_assets = 1024;
inline constexpr std::size_t max_audio_asset_bytes = std::size_t{2} * 1024 * 1024 * 1024;
inline constexpr std::size_t max_audio_asset_samples = max_audio_asset_bytes / sizeof(float);
inline constexpr unsigned min_audio_asset_rate = 8000, max_audio_asset_rate = 192000;
inline constexpr unsigned max_audio_asset_channels = 2;
inline constexpr std::size_t asset_waveform_bins = 128;
struct AssetWaveformBin { float low{}, high{}; };

struct AudioAssetMetadata {
    std::string digest;
    std::string media_type;
    std::uint64_t bytes{};
    unsigned rate{}, channels{};
    std::uint64_t frames{};
    bool operator==(const AudioAssetMetadata&) const = default;
};

bool valid_content_digest(std::string_view) noexcept;
void validate_audio_asset_metadata(const AudioAssetMetadata&);

// Immutable original bytes and interleaved full-rate float samples. Only the media
// boundary constructs verified content. Snapshot copies share this allocation.
class AudioAssetContent {
public:
    const AudioAssetMetadata& metadata() const noexcept { return metadata_; }
    std::span<const std::uint8_t> encoded() const noexcept { return encoded_; }
    std::span<const float> samples() const noexcept { return samples_; }
    std::span<const AssetWaveformBin> waveform() const noexcept { return waveform_; }

    AudioAssetContent(const AudioAssetContent&) = delete;
    AudioAssetContent& operator=(const AudioAssetContent&) = delete;

private:
    friend class AssetMedia;
    AudioAssetContent(AudioAssetMetadata, std::vector<std::uint8_t>, std::vector<float>);
    AudioAssetMetadata metadata_;
    std::vector<std::uint8_t> encoded_;
    std::vector<float> samples_;
    std::array<AssetWaveformBin, asset_waveform_bins> waveform_{};
};

enum class AssetAvailability { available, missing, corrupt, resource_limit };

struct AudioAsset {
    AudioAssetId id;
    std::string name;
    AudioAssetMetadata metadata;
    std::shared_ptr<const AudioAssetContent> content{};
    AssetAvailability issue{AssetAvailability::missing};

    AssetAvailability availability() const noexcept {
        return content ? AssetAvailability::available : issue;
    }

    bool operator==(const AudioAsset& other) const {
        return id == other.id && name == other.name && metadata == other.metadata;
    }
};

} // namespace kj
