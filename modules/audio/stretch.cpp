// The only file that knows the stretching library (ADR-057).
#include "stretch.hpp"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wconversion"
#endif
#include <signalsmith-stretch.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <mutex>
#include <numbers>

namespace kj {
namespace {

using Samples = std::vector<float>;

void check(std::stop_token stop) {
    if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Audio preparation was cancelled");
}

// Pitch and length move together: a band-limited interpolation with no analysis and no artifacts.
// Reads `samples` from frame `offset`, and may look beyond the window on both sides.
Samples resample(std::span<const float> samples, unsigned channels, std::uint64_t offset, std::uint64_t frames, std::uint64_t played,
                 std::stop_token stop) {
    constexpr int zeros = 16, steps = 256; // Zero crossings on each side of the kernel, and table steps between them.
    static const auto kernel = [] {
        std::array<double, zeros * steps + 2> table{};
        for (int i = 0; i <= zeros * steps; ++i) {
            const double t = static_cast<double>(i) / steps, x = std::numbers::pi * t;
            table[static_cast<std::size_t>(i)] = (i ? std::sin(x) / x : 1.0) * 0.5 * (1 + std::cos(x / zeros));
        }
        return table;
    }();
    const auto total = static_cast<std::int64_t>(samples.size() / channels);
    const double speed = static_cast<double>(frames) / static_cast<double>(played);
    const double cutoff = std::min(1.0, 1.0 / speed), reach = zeros / cutoff; // A faster tape needs a lower cutoff.
    Samples result(static_cast<std::size_t>(played) * channels);
    for (std::uint64_t i = 0; i < played; ++i) {
        if (i % 65'536 == 0) check(stop);
        const double at = static_cast<double>(offset) + static_cast<double>(i) * speed;
        const auto first = std::max<std::int64_t>(0, static_cast<std::int64_t>(std::ceil(at - reach)));
        const auto last = std::min(total - 1, static_cast<std::int64_t>(std::floor(at + reach)));
        std::array<double, 2> sum{};
        for (auto frame = first; frame <= last; ++frame) {
            const double place = std::abs(static_cast<double>(frame) - at) * cutoff * steps;
            const auto index = static_cast<std::size_t>(place);
            const double weight = std::lerp(kernel[index], kernel[index + 1], place - static_cast<double>(index)) * cutoff;
            for (unsigned c = 0; c < channels; ++c)
                sum[c] += weight * static_cast<double>(samples[static_cast<std::size_t>(frame) * channels + c]);
        }
        for (unsigned c = 0; c < channels; ++c) result[static_cast<std::size_t>(i) * channels + c] = static_cast<float>(sum[c]);
    }
    return result;
}

// One channel of an interleaved window. Reads past its end are silence, which gives the last frames their right side.
struct Input {
    std::span<const float> window;
    unsigned channels;
    std::int64_t start{};
    struct Channel {
        const Input& input;
        unsigned side;
        float operator[](int i) const {
            const auto at = static_cast<std::size_t>(input.start + i) * input.channels + side;
            return at < input.window.size() ? input.window[at] : 0.0f;
        }
    };
    Channel operator[](int side) const { return {*this, static_cast<unsigned>(side)}; }
};

struct Output {
    Samples& samples;
    unsigned channels;
    std::uint64_t start;
    struct Channel {
        const Output& output;
        unsigned side;
        float& operator[](int i) const {
            return output.samples[static_cast<std::size_t>(output.start + static_cast<std::uint64_t>(i)) * output.channels + side];
        }
    };
    Channel operator[](int side) const { return {*this, static_cast<unsigned>(side)}; }
};

Samples stretch(const AudioAssetContent& content, std::uint64_t offset, std::uint64_t frames, std::uint64_t played,
                std::stop_token stop) {
    const auto channels = content.metadata().channels, rate = content.metadata().rate;
    const auto window = content.samples().subspan(static_cast<std::size_t>(offset) * channels, static_cast<std::size_t>(frames) * channels);
    signalsmith::stretch::SignalsmithStretch<float> engine(1); // A fixed seed: the same region always sounds the same.
    engine.presetDefault(static_cast<int>(channels), static_cast<float>(rate));
    const double speed = static_cast<double>(frames) / static_cast<double>(played);
    const auto seek = engine.outputSeekLength(static_cast<float>(speed));
    engine.outputSeek(Input{window, channels}, seek);
    Samples result(static_cast<std::size_t>(played) * channels);
    constexpr std::uint64_t block = 32'768;
    std::int64_t read = 0;
    for (std::uint64_t at = 0; at < played; at += block) {
        check(stop);
        const auto count = std::min(block, played - at);
        const auto next = std::llround(static_cast<double>(at + count) * speed);
        engine.process(Input{window, channels, seek + read}, static_cast<int>(next - read), Output{result, channels, at},
                       static_cast<int>(count));
        read = next;
    }
    return result;
}

// Playback plans are rebuilt after every edit, so unchanged regions must not be stretched again.
class Cache {
public:
    std::shared_ptr<const Samples> find(const AudioRegion& region, const std::shared_ptr<const AudioAssetContent>& content) {
        std::lock_guard lock(mutex_);
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (it->offset == region.offset && it->frames == region.frames && it->stretch == region.stretch &&
                it->pitch == region.pitch && it->content.lock() == content) {
                entries_.splice(entries_.begin(), entries_, it);
                return entries_.front().samples;
            }
        return {};
    }
    void store(const AudioRegion& region, const std::shared_ptr<const AudioAssetContent>& content, std::shared_ptr<const Samples> samples) {
        std::lock_guard lock(mutex_);
        std::erase_if(entries_, [](const Entry& entry) { return entry.content.expired(); });
        entries_.push_front({content, region.offset, region.frames, region.stretch, region.pitch, std::move(samples)});
        std::size_t held = 0;
        for (auto it = entries_.begin(); it != entries_.end();) {
            held += it->samples->size();
            // Plans keep what they play; this only bounds what stays behind for the next plan.
            if (held > limit && it != entries_.begin()) it = entries_.erase(it);
            else ++it;
        }
    }

private:
    static constexpr std::size_t limit = 64 * 1024 * 1024; // Samples, 256 MiB.
    struct Entry {
        std::weak_ptr<const AudioAssetContent> content;
        std::uint64_t offset, frames;
        std::uint32_t stretch;
        int pitch;
        std::shared_ptr<const Samples> samples;
    };
    std::mutex mutex_;
    std::list<Entry> entries_;
};

} // namespace

std::shared_ptr<const std::vector<float>> stretch_region(const AudioRegion& region,
                                                         const std::shared_ptr<const AudioAssetContent>& content, std::stop_token stop) {
    if (region.stretch == unit_stretch && region.pitch == 0) return {};
    static Cache cache;
    if (auto found = cache.find(region, content)) return found;
    const auto played = played_frames(region);
    // Within a cent of the tape's own pitch nothing needs to be analysed.
    const bool tape = std::abs(-1200.0 * std::log2(static_cast<double>(region.stretch) / unit_stretch) - region.pitch) < 1.0;
    const auto channels = content->metadata().channels;
    Samples result;
    if (tape) result = resample(content->samples(), channels, region.offset, region.frames, played, stop);
    else if (region.pitch == 0) result = stretch(*content, region.offset, region.frames, played, stop);
    else {
        // The engine's own pitch shift detunes low notes by up to 20 cents, but its stretch keeps every pitch. So stretch
        // by the pitch as well and let the tape take it back: that moves the pitch exactly.
        const auto ratio = std::pow(2.0, region.pitch / 1200.0);
        const auto between = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::llround(static_cast<double>(played) * ratio)));
        result = resample(stretch(*content, region.offset, region.frames, between, stop), channels, 0, between, played, stop);
    }
    auto samples = std::make_shared<const Samples>(std::move(result));
    cache.store(region, content, samples);
    return samples;
}

} // namespace kj
