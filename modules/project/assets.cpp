#include <kj/assets.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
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
        value.frames == 0 ||
        value.frames > max_audio_asset_samples / value.channels)
        throw Error(ErrorCode::limit, "Audio asset exceeds its media limits");
}

std::uint64_t audio_asset_memory(const AudioAssetMetadata& value) noexcept {
    // Each further peak level holds a quarter of the one below, and one more bin at most.
    const auto bins = value.frames / waveform_peak_block * waveform_peak_fanout / (waveform_peak_fanout - 1) + 32;
    return sizeof(AudioAssetContent) + value.channels * (value.frames * sizeof(float) + bins * sizeof(WaveformPeak));
}

AudioAssetContent::AudioAssetContent(AudioAssetMetadata metadata, AudioAssetFile file, std::vector<float> samples,
                                     std::unique_ptr<const AudioSampleStore> store)
    : metadata_(std::move(metadata)), file_(std::move(file)), samples_(std::move(samples)), store_(std::move(store)) {
    const auto all = this->samples();
    const auto frames = static_cast<std::size_t>(metadata_.frames);
    for (std::size_t i = 0; i < waveform_.size(); ++i) {
        const auto first = i * frames / waveform_.size();
        const auto last = std::max(first + 1, (i + 1) * frames / waveform_.size());
        const auto from = all.begin() + static_cast<std::ptrdiff_t>(first * metadata_.channels);
        const auto to = all.begin() + static_cast<std::ptrdiff_t>(last * metadata_.channels);
        const auto bounds = std::minmax_element(from, to);
        waveform_[i] = {*bounds.first, *bounds.second};
    }
    const auto channels = metadata_.channels;
    if (channels == 0 || all.size() < static_cast<std::size_t>(frames) * channels) return;
    std::vector<WaveformPeak> level((frames + waveform_peak_block - 1) / waveform_peak_block * channels);
    for (std::size_t bin = 0; bin * waveform_peak_block < frames; ++bin) {
        const auto first = bin * waveform_peak_block;
        const auto last = std::min(frames, first + waveform_peak_block);
        for (unsigned channel = 0; channel < channels; ++channel) {
            auto low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
            double energy = 0;
            for (auto frame = first; frame < last; ++frame) {
                const auto value = all[frame * channels + channel];
                low = std::min(low, value);
                high = std::max(high, value);
                energy += static_cast<double>(value) * value;
            }
            level[bin * channels + channel] = {low, high, static_cast<float>(energy / static_cast<double>(last - first))};
        }
    }
    peaks_.push_back(std::move(level));
    while (peaks_.back().size() > channels) {
        const auto& below = peaks_.back();
        const auto bins = below.size() / channels;
        std::vector<WaveformPeak> above((bins + waveform_peak_fanout - 1) / waveform_peak_fanout * channels);
        const auto block = waveform_peak_block * static_cast<std::size_t>(std::pow(waveform_peak_fanout, peaks_.size() - 1));
        for (std::size_t bin = 0; bin < above.size() / channels; ++bin) {
            for (unsigned channel = 0; channel < channels; ++channel) {
                auto low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
                double energy = 0, weight = 0;
                for (std::size_t child = bin * waveform_peak_fanout; child < std::min(bins, (bin + 1) * waveform_peak_fanout); ++child) {
                    const auto& peak = below[child * channels + channel];
                    const auto start = child * block;
                    const auto count = static_cast<double>(std::min<std::size_t>(frames, start + block) - start);
                    low = std::min(low, peak.low);
                    high = std::max(high, peak.high);
                    energy += peak.mean_square * count;
                    weight += count;
                }
                above[bin * channels + channel] = {low, high, static_cast<float>(energy / weight)};
            }
        }
        peaks_.push_back(std::move(above));
    }
}

std::vector<std::uint8_t> AudioAssetContent::encoded() const {
    if (file_.width == 0) return file_.container;
    const auto all = samples();
    const auto size = all.size() * file_.width;
    const auto split = file_.container.begin() + static_cast<std::ptrdiff_t>(file_.samples_at);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(file_.container.size() + size + size % 2);
    bytes.assign(file_.container.begin(), split);
    for (unsigned i = 0; i < 4; ++i) bytes[file_.samples_at - 4 + i] = static_cast<std::uint8_t>(size >> (8 * i));
    bytes.resize(file_.samples_at + size);
    auto* out = bytes.data() + file_.samples_at;
    // A float holds every integer sample of up to 24 bits exactly, so this inverts the decoder.
    const auto half = static_cast<float>(1u << (8 * std::min(file_.width, 3u) - 1));
    for (const auto sample : all) {
        const auto word = file_.floating ? std::bit_cast<std::uint32_t>(sample)
            : static_cast<std::uint32_t>(static_cast<std::int32_t>(sample * half) + (file_.width == 1 ? 128 : 0));
        for (unsigned i = 0; i < file_.width; ++i) *out++ = static_cast<std::uint8_t>(word >> (8 * i));
    }
    if (size % 2) bytes.push_back(file_.padding);
    bytes.insert(bytes.end(), split, file_.container.end());
    return bytes;
}

std::uint64_t AudioAssetContent::memory_bytes() const noexcept {
    std::lock_guard lock(resident_mutex_);
    return sizeof(*this) + file_.container.size() + (samples_.size() + resident_.size()) * sizeof(float) + peak_bytes();
}

std::span<const float> AudioAssetContent::resident_samples() const {
    if (!store_) return samples_;
    std::lock_guard lock(resident_mutex_);
    if (resident_.empty()) {
        const auto all = store_->samples();
        if (all.size_bytes() > max_resident_sample_bytes)
            throw Error(ErrorCode::limit, "This recording plays from the disk and is too long for an instrument or effect. Use a shorter part of it");
        std::vector<float> copy(all.size());
        if (!store_->read(0, copy)) throw Error(ErrorCode::io, "Cannot read a recording back from the disk for temporary files");
        resident_ = std::move(copy);
    }
    return resident_;
}

std::size_t AudioAssetContent::peak_bytes() const noexcept {
    std::size_t bytes = 0;
    for (const auto& level : peaks_) bytes += level.size() * sizeof(WaveformPeak);
    return bytes;
}

void AudioAssetContent::accumulate(Accumulator& sum, unsigned channel, std::size_t level,
                                   std::uint64_t first, std::uint64_t last) const noexcept {
    const auto channels = metadata_.channels;
    const auto all = samples();
    if (first >= last) return;
    if (level == 0 || peaks_.empty()) {
        for (auto frame = first; frame < last; ++frame) {
            const auto value = all[static_cast<std::size_t>(frame * channels + channel)];
            sum.low = std::min(sum.low, value);
            sum.high = std::max(sum.high, value);
            sum.energy += static_cast<double>(value) * value;
        }
        sum.count += last - first;
        return;
    }
    // Level n (from 1) stores bins of waveform_peak_block * fanout^(n-1) frames.
    std::uint64_t block = waveform_peak_block;
    for (std::size_t i = 1; i < level; ++i) block *= waveform_peak_fanout;
    const auto aligned_first = (first + block - 1) / block * block;
    const auto aligned_last = std::max(aligned_first, last / block * block);
    if (aligned_first >= last || aligned_first == aligned_last) {
        accumulate(sum, channel, level - 1, first, last);
        return;
    }
    accumulate(sum, channel, level - 1, first, aligned_first);
    const auto& bins = peaks_[level - 1];
    for (auto start = aligned_first; start < aligned_last; start += block) {
        const auto& peak = bins[static_cast<std::size_t>(start / block) * channels + channel];
        sum.low = std::min(sum.low, peak.low);
        sum.high = std::max(sum.high, peak.high);
        sum.energy += static_cast<double>(peak.mean_square) * static_cast<double>(block);
        sum.count += block;
    }
    accumulate(sum, channel, level - 1, aligned_last, last);
}

WaveformSummary AudioAssetContent::summarize(unsigned channel, std::uint64_t first, std::uint64_t last) const noexcept {
    last = std::min(last, metadata_.frames);
    if (channel >= metadata_.channels || first >= last) return {};
    Accumulator sum{std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest(), 0, 0};
    std::size_t level = 0;
    for (std::uint64_t block = waveform_peak_block; level < peaks_.size() && block * 2 <= last - first; block *= waveform_peak_fanout)
        ++level;
    accumulate(sum, channel, level, first, last);
    return {sum.low, sum.high, static_cast<float>(std::sqrt(sum.energy / static_cast<double>(sum.count)))};
}

} // namespace kj
