#include <kj/playback.hpp>
#include <kj/sample_pair.hpp>

#include <cmath>

namespace kj {

PairMeasurement measure_pair(const Project& project, const PlacedPair& pair) {
    const auto view = [&](AudioAssetId id) {
        const auto* asset = find_asset(project, id);
        if (!asset || !asset->content) throw Error(ErrorCode::invalid, "Measuring needs the audio of both recordings");
        const auto& meta = asset->content->metadata();
        return SampleView{asset->content->samples(), meta.rate, meta.channels, {0, meta.frames}};
    };
    auto from = view(pair.from);
    const auto to = view(pair.to);
    from.range = {pair.start, std::min(pair.end, pair.start + std::uint64_t{pair.rate} * sample_analysis_max_seconds)};
    // Files that start apart hold the same moment at different places.
    const auto found = compare_samples(from, to, -static_cast<double>(pair.shift));
    const auto permille = [](double value) { return static_cast<unsigned>(std::lround(std::clamp(value, 0.0, 1.0) * 1000)); };
    return {pair.from, pair.to, std::llround(found.delay * 1e6 / pair.rate), found.inverted, permille(found.strength), permille(found.clarity),
            from.range.start, from.range.end - from.range.start, sample_pair_version};
}

} // namespace kj
