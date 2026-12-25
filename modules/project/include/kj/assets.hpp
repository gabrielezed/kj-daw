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

// Memory that a recording takes once loaded: its samples and the peak cache.
std::uint64_t audio_asset_memory(const AudioAssetMetadata&) noexcept;

// What a recording's file holds besides its samples, so that the exact file can be written again from them (ADR-090).
struct AudioAssetFile {
    // The WAV file with an empty data chunk. The whole file when `width` is 0, because floats cannot return its samples.
    std::vector<std::uint8_t> container;
    std::size_t samples_at{}; // Where the samples go in the container
    unsigned width{};         // Bytes per sample in the file
    bool floating{};
    std::uint8_t padding{};   // Follows a data chunk of odd size
};

// Immutable interleaved full-rate float samples of a recording, with what it takes to rebuild its original bytes.
// Only the media boundary constructs verified content. Snapshot copies share this allocation.
class AudioAssetContent {
public:
    const AudioAssetMetadata& metadata() const noexcept { return metadata_; }
    // The original file, byte for byte. Builds a new copy at each call.
    std::vector<std::uint8_t> encoded() const;
    // The original file with its samples left out, to read other chunks. Files kept whole include them.
    std::span<const std::uint8_t> container() const noexcept { return file_.container; }
    std::uint64_t memory_bytes() const noexcept;
    std::span<const float> samples() const noexcept { return samples_; }
    std::span<const AssetWaveformBin> waveform() const noexcept { return waveform_; }
    // Exact minimum, maximum and RMS of one channel over the half-open frame range.
    WaveformSummary summarize(unsigned channel, std::uint64_t first, std::uint64_t last) const noexcept;
    std::size_t peak_bytes() const noexcept;

    AudioAssetContent(const AudioAssetContent&) = delete;
    AudioAssetContent& operator=(const AudioAssetContent&) = delete;

private:
    friend class AssetMedia;
    AudioAssetContent(AudioAssetMetadata, AudioAssetFile, std::vector<float>);
    AudioAssetMetadata metadata_;
    AudioAssetFile file_;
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
