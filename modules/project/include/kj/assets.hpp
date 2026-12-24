#pragma once

#include <kj/foundation.hpp>

#include <array>
#include <memory>
#include <optional>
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
// Multi-resolution peak cache. The first level summarizes 64 frames and each further
// level summarizes four bins of the level below, so any range query touches few bins.
inline constexpr std::size_t waveform_peak_block = 64, waveform_peak_fanout = 4;
struct WaveformPeak { float low{}, high{}, mean_square{}; };
struct WaveformSummary {
    float low{}, high{}, rms{};
    bool operator==(const WaveformSummary&) const = default;
};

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
    // Exact minimum, maximum and RMS of one channel over the half-open frame range.
    WaveformSummary summarize(unsigned channel, std::uint64_t first, std::uint64_t last) const noexcept;
    std::size_t peak_bytes() const noexcept;

    AudioAssetContent(const AudioAssetContent&) = delete;
    AudioAssetContent& operator=(const AudioAssetContent&) = delete;

private:
    friend class AssetMedia;
    AudioAssetContent(AudioAssetMetadata, std::vector<std::uint8_t>, std::vector<float>);
    AudioAssetMetadata metadata_;
    std::vector<std::uint8_t> encoded_;
    std::vector<float> samples_;
    std::array<AssetWaveformBin, asset_waveform_bins> waveform_{};
    // peaks_[level][bin * channels + channel]
    std::vector<std::vector<WaveformPeak>> peaks_;
    struct Accumulator { float low, high; double energy; std::uint64_t count; };
    void accumulate(Accumulator&, unsigned channel, std::size_t level, std::uint64_t first, std::uint64_t last) const noexcept;
};

enum class AssetAvailability { available, missing, corrupt, resource_limit };

// The tempo that a musician confirmed for a recording (ADR-063). Beats fall at `first_beat + n * 60 / BPM`, also before
// it, and every `beats_per_bar`th one from there starts a bar.
struct AssetTempo {
    unsigned milli_bpm;
    std::uint64_t first_beat{}; // Frame of the asset, the start of bar 1
    unsigned beats_per_bar{4};
    bool operator==(const AssetTempo&) const = default;
};
inline constexpr unsigned max_beats_per_bar = 32;

struct AudioAsset {
    AudioAssetId id;
    std::string name;
    AudioAssetMetadata metadata;
    std::shared_ptr<const AudioAssetContent> content{};
    AssetAvailability issue{AssetAvailability::missing};
    std::optional<AssetTempo> tempo{};

    AssetAvailability availability() const noexcept {
        return content ? AssetAvailability::available : issue;
    }

    bool operator==(const AudioAsset& other) const {
        return id == other.id && name == other.name && metadata == other.metadata && tempo == other.tempo;
    }
};

} // namespace kj
