#include <kj/mix_comparison.hpp>

#include "production_render.hpp"

#include <kj/listening.hpp>
#include <kj/render.hpp>

#include <algorithm>
#include <cmath>

namespace kj {
namespace {

// The analyzer hears 16-bit audio. A render that peaks above full scale is measured lower, and the result put back.
std::optional<double> measured_lufs(const ChannelRender& render) {
    const auto scale = render.peak > 1.0 ? 1.0 / render.peak : 1.0;
    const auto analyzer = listening_analyzer("loudness").begin(render.sample_rate, 2);
    std::array<std::int16_t, 4096> chunk;
    std::size_t filled{};
    for (std::uint64_t frame = 0; frame < render.frames(); ++frame) {
        for (unsigned side = 0; side < 2; ++side) {
            const auto sample = render.samples[static_cast<std::size_t>(frame * render.channels + (render.channels == 2 ? side : 0))];
            chunk[filled++] = quantize_pcm16(static_cast<float>(sample * scale));
        }
        if (filled < chunk.size() && frame + 1 < render.frames()) continue;
        analyzer->feed(std::span(chunk).first(filled));
        filled = 0;
    }
    const auto data = analyzer->finish();
    for (const auto& measure : listening_analyzer("loudness").measure(data.get(), {0, render.frames()}, render.frames()))
        if (measure.name == "integratedLufs" && measure.value) return *measure.value - 20 * std::log10(scale);
    return {};
}

} // namespace

MixRender render_mix(const Project& project, TickRange range, unsigned sample_rate, const DeviceCatalog& devices, ProcessorDomain* domain,
                     std::stop_token stop, const std::function<void(ChannelRenderProgress)>& progress) {
    ChannelRenderRequest request;
    request.range = range;
    request.sample_rate = sample_rate;
    request.domain = domain;
    MixRender result{render_channel(project, request, devices, stop, progress)};
    result.lufs = measured_lufs(result.audio);
    return result;
}

std::array<int, 2> matched_levels(const ComparedMixes& mixes) {
    if (!mixes[0].lufs || !mixes[1].lufs) return {};
    const auto target = std::min(*mixes[0].lufs, *mixes[1].lufs);
    const auto level = [&](const ComparedMix& mix) {
        return std::max(static_cast<int>(std::lround(100 * (target - *mix.lufs))), min_gain);
    };
    return {level(mixes[0]), level(mixes[1])};
}

std::shared_ptr<const Project> listening_project(const Project& source, Tick start, const ComparedMixes& mixes, std::size_t heard, bool match) {
    auto result = std::make_shared<Project>();
    result->name = source.name;
    result->tempos = source.tempos;
    result->meters = source.meters;
    result->next_timing_id = source.next_timing_id;
    // IDs of their own, so that nothing of the song is taken for one of these tracks.
    result->next_id = source.next_id;
    result->next_asset_id = source.next_asset_id;
    const auto levels = match ? matched_levels(mixes) : std::array<int, 2>{};
    for (std::size_t i = 0; i < mixes.size(); ++i) {
        if (!mixes[i].audio) throw Error(ErrorCode::invalid, "A mix has no audio to compare");
        const AudioAssetId asset{result->next_asset_id++};
        const auto& media = mixes[i].audio->metadata();
        result->assets.push_back({asset, mixes[i].name, media, mixes[i].audio});
        Track track;
        track.id = {result->next_id++};
        track.name = mixes[i].name;
        track.instrument = audio_only_device;
        track.mix.gain = levels[i];
        track.mix.mute = i != heard;
        track.regions.push_back({{result->next_id++}, asset, start, 0, media.frames});
        result->tracks.push_back(std::move(track));
    }
    validate(*result);
    return result;
}

} // namespace kj
