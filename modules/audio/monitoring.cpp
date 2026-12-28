#include <kj/monitoring.hpp>

#include <kj/timing.hpp>

#include <algorithm>
#include <utility>

namespace kj {

bool monitors(const Project& project) noexcept {
    return std::ranges::any_of(project.tracks, [](const Track& track) { return track.input.first && track.input.monitor; });
}

Project monitoring_project(const Project& project, Tick at) {
    // TempoIndex needs a rate, but the tempo at a place does not depend on it.
    Project heard(project.name, TempoIndex(project.tempos, 48'000).tempo_at(at), project.next_id, {});
    heard.meters.front().meter = MeterIndex(project.meters).position(at).meter;
    heard.master_gain = project.master_gain;
    heard.assets = project.assets; // For the effects that play audio.
    heard.next_asset_id = project.next_asset_id;
    const auto audibility = track_audibility(project);
    for (std::size_t i = 0; i < project.tracks.size(); ++i) {
        const auto& source = project.tracks[i];
        if (!source.input.first || !source.input.monitor) continue;
        auto& track = heard.tracks.emplace_back();
        track.id = source.id;
        track.name = source.name;
        track.input = source.input;
        track.mix = source.mix;
        track.mix.solo = false;
        track.mix.mute = audibility[i].muted; // Players keep hearing themselves when another track is soloed.
        track.inserts = source.inserts;
        track.effects_bypass = source.effects_bypass;
        for (auto& insert : track.inserts) {
            insert.key = {};
            insert.notes = {};
        }
    }
    return heard;
}

MixPlan prepare_monitoring_mix(const Project& monitoring, const PlaybackPlan& plan, std::vector<LatentInsert>* skipped) {
    auto direct = monitoring;
    const auto budget = static_cast<unsigned>(monitoring_delay_ms * plan.rate / 1000);
    for (auto& track : direct.tracks) {
        unsigned total{};
        for (auto& insert : track.inserts) {
            const auto lane = std::ranges::find_if(plan.effect_lanes, [&](const auto& item) {
                return item->owner == track.id.value && item->slot == insert.id;
            });
            if (insert.bypass || lane == plan.effect_lanes.end()) continue;
            if (total + (*lane)->latency <= budget) {
                total += (*lane)->latency;
                continue;
            }
            insert.bypass = true;
            if (skipped && !track.effects_bypass) skipped->push_back({track.id, insert.id, (*lane)->latency});
        }
    }
    auto mix = prepare_mix(direct, plan, true);
    // The arrangement needs every track at the same time. A player needs each one as soon as possible.
    for (auto& route : mix.routes) {
        route.output_delay = 0;
        route.output_line = no_delay_line;
        route.effects.line = no_delay_line; // The dry side of a bypassed chain need not wait either.
    }
    mix.compensated_channels.clear();
    mix.compensation.reset();
    mix.latency = 0;
    return mix;
}

} // namespace kj
