#include <kj/assets.hpp>

#include <algorithm>
#include <utility>

namespace kj {

bool valid_content_digest(std::string_view value) noexcept {
    return value.size() == 64 && std::ranges::all_of(value, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

void validate_audio_asset_metadata(const AudioAssetMetadata& value) {
    if (!valid_content_digest(value.digest) || value.media_type.empty() || value.media_type.size() > 64 ||
        !std::ranges::all_of(value.media_type, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '/' || c == '-' || c == '.' || c == '+';
        }))
        throw Error(ErrorCode::invalid, "Invalid audio asset content identity");
    if (value.bytes == 0 || value.bytes > max_audio_asset_bytes ||
        value.rate < min_audio_asset_rate || value.rate > max_audio_asset_rate ||
        value.channels == 0 || value.channels > max_audio_asset_channels ||
        value.frames == 0 || value.frames > max_audio_asset_seconds * value.rate ||
        value.frames > max_audio_asset_samples / value.channels)
        throw Error(ErrorCode::limit, "Audio asset exceeds its media limits");
}

AudioAssetContent::AudioAssetContent(AudioAssetMetadata metadata, std::vector<std::uint8_t> encoded,
                                     std::vector<float> samples)
    : metadata_(std::move(metadata)), encoded_(std::move(encoded)), samples_(std::move(samples)) {
    const auto frames = static_cast<std::size_t>(metadata_.frames);
    for (std::size_t i = 0; i < waveform_.size(); ++i) {
        const auto first = i * frames / waveform_.size();
        const auto last = std::max(first + 1, (i + 1) * frames / waveform_.size());
        const auto from = samples_.begin() + static_cast<std::ptrdiff_t>(first * metadata_.channels);
        const auto to = samples_.begin() + static_cast<std::ptrdiff_t>(last * metadata_.channels);
        const auto bounds = std::minmax_element(from, to);
        waveform_[i] = {*bounds.first, *bounds.second};
    }
}

} // namespace kj
