#include <kj/phase.hpp>

#include <kj/sample_analysis.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <numbers>
#include <set>
#include <tuple>

namespace kj {
namespace {

void add_omission(std::vector<PhaseOmission>& list, PhaseReason reason, Tick start, Tick end) {
    if (end <= start) return;
    if (!list.empty() && list.back().reason == reason && start <= list.back().end) {
        if (end > list.back().end) list.back().end = end;
        return;
    }
    list.push_back({reason, start, end});
}

void normalize_omissions(std::vector<PhaseOmission>& list) {
    std::ranges::stable_sort(list, {}, [](const PhaseOmission& item) {
        return std::tie(item.start.value, item.end.value, item.reason);
    });
    std::vector<PhaseOmission> result;
    for (const auto& item : list) add_omission(result, item.reason, item.start, item.end);
    list = std::move(result);
}

struct ItemInfo {
    AudioAssetId asset{};
    unsigned rate{}, channels{};
    std::uint64_t offset{};
    std::int64_t frameStart{}, frameEnd{};
    std::int64_t origin{}; // Project frame of source frame 0.
    std::shared_ptr<const AudioAssetContent> content;
    Tick clipStart{}, clipEnd{};
    bool usable{};
    PhaseReason reason{};
};

struct TrackItems {
    std::vector<ItemInfo> items;
};

struct CellState {
    bool usable{};
    const ItemInfo* item{};
    PhaseReason reason{};
};

CellState classify_cell(const TrackItems& track, Tick from, Tick to) {
    int plain = 0;
    const ItemInfo* item = nullptr;
    bool excluded = false, nuisance = false;
    PhaseReason excluded_reason{}, nuisance_reason{};
    for (const auto& entry : track.items) {
        if (!(entry.clipStart <= from && to <= entry.clipEnd)) continue;
        if (entry.usable) {
            ++plain;
            item = plain == 1 ? &entry : nullptr;
        } else {
            if (!excluded) excluded = true, excluded_reason = entry.reason;
            if (entry.reason != PhaseReason::muted && !nuisance) nuisance = true, nuisance_reason = entry.reason;
        }
    }
    CellState state;
    if (plain >= 2) {
        state.reason = PhaseReason::overlapping;
        return state;
    }
    if (plain == 1 && !nuisance) {
        state.usable = true;
        state.item = item;
        return state;
    }
    if (nuisance) state.reason = nuisance_reason;
    else if (excluded) state.reason = excluded_reason;
    else state.reason = PhaseReason::no_audio;
    return state;
}

PhaseReason pair_reason(const CellState& first, const CellState& second) {
    if (first.usable && !second.usable)
        return second.reason == PhaseReason::no_audio ? PhaseReason::single_sided : second.reason;
    if (!first.usable && second.usable)
        return first.reason == PhaseReason::no_audio ? PhaseReason::single_sided : first.reason;
    if (first.reason == PhaseReason::overlapping || second.reason == PhaseReason::overlapping)
        return PhaseReason::overlapping;
    if (first.reason == PhaseReason::no_audio && second.reason == PhaseReason::no_audio) return PhaseReason::no_audio;
    if (first.reason == PhaseReason::no_audio) return second.reason;
    return first.reason;
}

std::vector<PhaseOmission> track_omissions(const TrackItems& track, TickRange effective) {
    std::vector<PhaseOmission> result;
    for (const auto& item : track.items)
        if (!item.usable) add_omission(result, item.reason, item.clipStart, item.clipEnd);
    std::vector<Tick> bounds;
    for (const auto& item : track.items) {
        if (!item.usable) continue;
        bounds.push_back(item.clipStart);
        bounds.push_back(item.clipEnd);
    }
    std::ranges::sort(bounds);
    bounds.erase(std::unique(bounds.begin(), bounds.end()), bounds.end());
    for (std::size_t i = 0; i + 1 < bounds.size(); ++i) {
        const auto from = bounds[i], to = bounds[i + 1];
        int count = 0;
        for (const auto& item : track.items)
            if (item.usable && item.clipStart <= from && to <= item.clipEnd) ++count;
        if (count >= 2) add_omission(result, PhaseReason::overlapping, from, to);
    }
    if (track.items.empty() && effective.end > effective.start)
        add_omission(result, PhaseReason::no_audio, effective.start, effective.end);
    normalize_omissions(result);
    return result;
}

struct PlacementKey {
    AudioAssetId from{}, to{};
    unsigned rate{};
    std::int64_t shift{};
    auto operator<=>(const PlacementKey&) const = default;
};

struct MeasurementSpec {
    std::size_t pairIndex{}, fromTrack{}, toTrack{};
    AudioAssetId fromAsset{}, toAsset{};
    unsigned rate{};
    std::int64_t shift{};
    std::vector<TickRange> covered;
    std::vector<FrameRange> intervals;
    bool curveRequested{};
};

void append_covered(std::vector<TickRange>& ranges, Tick start, Tick end) {
    if (end <= start) return;
    if (!ranges.empty() && ranges.back().end >= start) {
        if (end > ranges.back().end) ranges.back().end = end;
        return;
    }
    ranges.push_back({start, end});
}

void append_interval(std::vector<FrameRange>& ranges, std::uint64_t start, std::uint64_t end) {
    if (end <= start) return;
    if (!ranges.empty() && ranges.back().end >= start) {
        if (end > ranges.back().end) ranges.back().end = end;
        return;
    }
    ranges.push_back({start, end});
}

} // namespace

void validate_phase_request(const Project& project, const PhaseRequest& request) {
    if (request.tracks.empty()) throw Error(ErrorCode::invalid, "Choose at least one track");
    if (request.tracks.size() > phase_max_tracks)
        throw Error(ErrorCode::limit, "Choose at most " + std::to_string(phase_max_tracks) + " tracks");
    if (request.range.start.value < 0 || request.range.end <= request.range.start || request.range.end.value > max_tick)
        throw Error(ErrorCode::invalid, "Choose a non-empty range inside the project");
    if (request.curves.size() > phase_max_curves)
        throw Error(ErrorCode::limit, "Ask for at most " + std::to_string(phase_max_curves) + " curves");
    std::set<std::uint64_t> chosen;
    for (const auto id : request.tracks) {
        if (!chosen.insert(id.value).second) throw Error(ErrorCode::invalid, "Choose each track once");
        if (std::ranges::find(project.tracks, id, &Track::id) == project.tracks.end())
            throw Error(ErrorCode::missing, "Track does not exist");
    }
    if (request.reference.value && !chosen.contains(request.reference.value))
        throw Error(ErrorCode::invalid, "The reference track must be one of the chosen tracks");
    for (const auto& [from, to] : request.curves)
        if (from.value == to.value || !chosen.contains(from.value) || !chosen.contains(to.value))
            throw Error(ErrorCode::invalid, "A curve pair must name two different chosen tracks");
}

std::optional<double> phase_worst_level_db(const PhaseMeasurement& measurement) {
    if (!measurement.clear || !measurement.has_level) return std::nullopt;
    return measurement.sum_level_db;
}

std::optional<double> phase_pair_worst_level_db(const PhasePairResult& pair) {
    std::optional<double> worst;
    for (const auto& measurement : pair.measurements) {
        const auto found = phase_worst_level_db(measurement);
        if (!found) continue;
        worst = worst ? std::min(*worst, *found) : *found;
    }
    return worst;
}

bool phase_measurement_needs_correction(const PhaseMeasurement& measurement) {
    if (!measurement.clear) return false;
    return measurement.heard_inverted || (measurement.has_level && measurement.sum_level_db <= phase_loss_threshold_db);
}

bool phase_pair_needs_correction(const PhasePairResult& pair) {
    return std::ranges::any_of(pair.measurements, phase_measurement_needs_correction);
}

bool phase_result_stale(const Project& current, const Project& analysed, const PhaseResult& result) {
    if (current.tempos != analysed.tempos) return true;
    const auto track = [](const Project& project, TrackId id) {
        return std::ranges::find(project.tracks, id, &Track::id);
    };
    const auto asset = [](const Project& project, AudioAssetId id) {
        return std::ranges::find(project.assets, id, &AudioAsset::id);
    };
    std::set<std::uint64_t> seen;
    for (const auto& entry : result.tracks) {
        auto id = entry.id;
        for (;;) {
            if (!seen.insert(id.value).second) break;
            const auto before = track(analysed, id);
            const auto now = track(current, id);
            if (before == analysed.tracks.end() || now == current.tracks.end()) return true;
            auto first = *before, second = *now;
            first.mix.solo = second.mix.solo = false;
            if (!(first == second)) return true;
            for (const auto& region : before->regions) {
                const auto check_asset = [&](AudioAssetId asset_id) {
                    const auto old_asset = asset(analysed, asset_id);
                    const auto new_asset = asset(current, asset_id);
                    return old_asset == analysed.assets.end() || new_asset == current.assets.end() ||
                           old_asset->metadata != new_asset->metadata || old_asset->content != new_asset->content;
                };
                if (check_asset(region.asset)) return true;
                for (const auto& take : region.takes)
                    if (check_asset(take.asset)) return true;
            }
            if (!before->parent.value) break;
            id = before->parent;
        }
    }
    return false;
}

PhaseResult analyze_phase(const Project& project, const PhaseRequest& request, std::stop_token stop,
                          const std::function<void(double)>& progress) {
    validate_phase_request(project, request);
    std::set<std::pair<std::uint64_t, std::uint64_t>> curveSet;
    for (const auto& [from, to] : request.curves)
        curveSet.emplace(std::min(from.value, to.value), std::max(from.value, to.value));
    if (progress) progress(0.0);
    check_audio_stop(stop);

    PhaseResult result;
    result.revision = request.revision;
    result.range = request.range;
    TickRange effective = request.range;
    {
        const TempoIndex clock48(project.tempos, 48'000);
        const auto start = clock48.frame(request.range.start).value;
        const auto limit_frame = start + std::uint64_t{48'000} * sample_analysis_max_seconds;
        const auto limit_tick = clock48.tick(SampleFrame{limit_frame});
        if (limit_tick < effective.end) {
            if (limit_tick > effective.start) effective.end = limit_tick;
            result.limited = true;
            add_omission(result.omitted, PhaseReason::time_limit, effective.end, request.range.end);
        }
    }
    result.analysed_range = effective;

    std::map<unsigned, TempoIndex> clocks;
    const auto clock_for = [&](unsigned rate) -> const TempoIndex& {
        return clocks.try_emplace(rate, project.tempos, rate).first->second;
    };

    std::vector<TrackItems> trackItems(request.tracks.size());
    result.tracks.resize(request.tracks.size());
    for (std::size_t index = 0; index < request.tracks.size(); ++index) {
        const auto found = std::ranges::find(project.tracks, request.tracks[index], &Track::id);
        if (found == project.tracks.end()) throw Error(ErrorCode::missing, "Track does not exist");
        const auto& track = *found;
        auto& info = result.tracks[index];
        info.id = track.id;
        info.name = track.name;
        info.inverted = track_inverted_as_heard(project, track.id);
        for (const auto& region : track.regions) {
            const auto* asset = find_asset(project, region.asset);
            if (!asset) throw Error(ErrorCode::missing, "An audio item references a missing asset");
            const auto tickEnd = region_end(project, region);
            const auto clipStart = std::max(region.start, effective.start);
            const auto clipEnd = std::min(tickEnd, effective.end);
            if (clipStart >= clipEnd) continue;
            ItemInfo item;
            item.asset = region.asset;
            item.rate = asset->metadata.rate;
            item.channels = asset->metadata.channels;
            item.offset = region.offset;
            item.content = asset->content;
            if (asset->metadata.channels > 1) info.stereo = true;
            const auto& clock = clock_for(item.rate);
            item.frameStart = static_cast<std::int64_t>(clock.frame(region.start).value);
            item.frameEnd = item.frameStart + static_cast<std::int64_t>(region.frames);
            item.origin = item.frameStart - static_cast<std::int64_t>(region.offset);
            item.clipStart = clipStart;
            item.clipEnd = clipEnd;
            if (region.muted) item.reason = PhaseReason::muted;
            else if (region.stretch != unit_stretch) item.reason = PhaseReason::stretched;
            else if (region.pitch != 0) item.reason = PhaseReason::pitched;
            else if (region.reversed) item.reason = PhaseReason::reversed;
            else if (!asset->content) item.reason = PhaseReason::offline;
            else item.usable = true;
            trackItems[index].items.push_back(std::move(item));
        }
        info.omitted = track_omissions(trackItems[index], effective);
    }

    std::vector<MeasurementSpec> specs;
    for (std::size_t i = 0; i < request.tracks.size(); ++i) {
        for (std::size_t j = i + 1; j < request.tracks.size(); ++j) {
            const auto pairIndex = result.pairs.size();
            std::vector<PhaseOmission> pairOmissions;
            std::map<PlacementKey, std::size_t> keys;
            std::vector<Tick> bounds{effective.start, effective.end};
            for (const auto& item : trackItems[i].items) bounds.push_back(item.clipStart), bounds.push_back(item.clipEnd);
            for (const auto& item : trackItems[j].items) bounds.push_back(item.clipStart), bounds.push_back(item.clipEnd);
            std::ranges::sort(bounds);
            bounds.erase(std::unique(bounds.begin(), bounds.end()), bounds.end());
            for (std::size_t b = 0; b + 1 < bounds.size(); ++b) {
                const auto t0 = bounds[b], t1 = bounds[b + 1];
                if (t1 <= effective.start || t0 >= effective.end || t0 >= t1) continue;
                const auto first = classify_cell(trackItems[i], t0, t1);
                const auto second = classify_cell(trackItems[j], t0, t1);
                if (!first.usable || !second.usable) {
                    add_omission(pairOmissions, pair_reason(first, second), t0, t1);
                    continue;
                }
                if (first.item->rate != second.item->rate) {
                    add_omission(pairOmissions, PhaseReason::sample_rate, t0, t1);
                    continue;
                }
                const auto rate = first.item->rate;
                const PlacementKey key{first.item->asset, second.item->asset, rate,
                                       second.item->origin - first.item->origin};
                auto found = keys.find(key);
                std::size_t specIndex{};
                if (found == keys.end()) {
                    specIndex = specs.size();
                    keys.emplace(key, specIndex);
                    MeasurementSpec spec;
                    spec.pairIndex = pairIndex;
                    spec.fromTrack = i;
                    spec.toTrack = j;
                    spec.fromAsset = key.from;
                    spec.toAsset = key.to;
                    spec.rate = rate;
                    spec.shift = key.shift;
                    const auto low = std::min(request.tracks[i].value, request.tracks[j].value);
                    const auto high = std::max(request.tracks[i].value, request.tracks[j].value);
                    spec.curveRequested = curveSet.contains({low, high});
                    specs.push_back(std::move(spec));
                } else specIndex = found->second;
                auto& spec = specs[specIndex];
                append_covered(spec.covered, t0, t1);
                const auto& clock = clock_for(rate);
                const auto rangeStart = static_cast<std::int64_t>(clock.frame(effective.start).value);
                const auto frameStart = std::max({static_cast<std::int64_t>(clock.frame(t0).value),
                                                  first.item->frameStart, second.item->frameStart});
                const auto frameEnd = std::min({static_cast<std::int64_t>(clock.frame(t1).value),
                                                first.item->frameEnd, second.item->frameEnd});
                if (frameStart < frameEnd) {
                    const auto start = static_cast<std::uint64_t>(frameStart - rangeStart);
                    const auto end = static_cast<std::uint64_t>(frameEnd - rangeStart);
                    append_interval(spec.intervals, start, end);
                }
            }
            normalize_omissions(pairOmissions);
            result.pairs.push_back({request.tracks[i], request.tracks[j], {}, std::move(pairOmissions)});
        }
    }
    if (specs.size() > phase_max_measurements)
        throw Error(ErrorCode::limit, "Too many separate placements to analyze at once. Choose a shorter range or fewer tracks");
    check_audio_stop(stop);

    std::map<unsigned, std::vector<PlacedSignal>> banks;
    const auto bank_for = [&](unsigned rate) -> std::vector<PlacedSignal>& {
        const auto existing = banks.find(rate);
        if (existing != banks.end()) return existing->second;
        const auto& clock = clock_for(rate);
        const auto rangeStart = static_cast<std::int64_t>(clock.frame(effective.start).value);
        const auto rangeEnd = static_cast<std::int64_t>(clock.frame(effective.end).value);
        std::vector<PlacedSignal> signals(result.tracks.size());
        for (std::size_t index = 0; index < signals.size(); ++index) signals[index].inverted = result.tracks[index].inverted;
        for (std::size_t trackIndex = 0; trackIndex < trackItems.size(); ++trackIndex) {
            for (const auto& item : trackItems[trackIndex].items) {
                if (!item.usable || item.rate != rate || !item.content) continue;
                const auto clipStart = std::max(item.frameStart, rangeStart);
                const auto clipEnd = std::min(item.frameEnd, rangeEnd);
                if (clipStart >= clipEnd) continue;
                const auto start = static_cast<std::uint64_t>(clipStart - rangeStart);
                const auto source = static_cast<std::uint64_t>(item.offset) +
                                    static_cast<std::uint64_t>(clipStart - item.frameStart);
                const auto length = static_cast<std::uint64_t>(clipEnd - clipStart);
                signals[trackIndex].pieces.push_back({item.content->samples(), item.channels, source, start, length});
            }
            std::ranges::sort(signals[trackIndex].pieces, {}, [](const PhasePiece& piece) { return piece.start; });
        }
        const auto [inserted, added] = banks.emplace(rate, std::move(signals));
        (void) added;
        return inserted->second;
    };

    std::vector<PhaseSummary> summaries(specs.size());
    std::map<unsigned, std::vector<std::size_t>> byRate;
    for (std::size_t index = 0; index < specs.size(); ++index) byRate[specs[index].rate].push_back(index);
    std::size_t rateIndex = 0;
    for (const auto& [rate, indices] : byRate) {
        check_audio_stop(stop);
        auto& bank = bank_for(rate);
        std::vector<PhasePairPlan> plans;
        plans.reserve(indices.size());
        for (const auto index : indices)
            plans.push_back({specs[index].fromTrack, specs[index].toTrack, specs[index].intervals});
        const auto report = [&](double fraction) {
            if (progress && !byRate.empty())
                progress(0.8 * (static_cast<double>(rateIndex) + fraction) / static_cast<double>(byRate.size()));
        };
        const auto measured = measure_phase_summaries(bank, rate, plans, stop,
                                                      progress ? std::function<void(double)>(report) : std::function<void(double)>{});
        for (std::size_t offset = 0; offset < indices.size(); ++offset) summaries[indices[offset]] = measured[offset];
        ++rateIndex;
    }

    for (std::size_t index = 0; index < specs.size(); ++index) {
        const auto& spec = specs[index];
        const auto& summary = summaries[index];
        auto& pair = result.pairs[spec.pairIndex];
        PhaseMeasurement measurement;
        measurement.from = spec.fromAsset;
        measurement.to = spec.toAsset;
        measurement.rate = spec.rate;
        measurement.shift = spec.shift;
        measurement.covered = spec.covered;
        measurement.spans = spec.intervals;
        for (const auto& span : spec.intervals) measurement.covered_frames += span.end - span.start;
        measurement.heard_delay_frames = summary.delay_frames;
        measurement.heard_delay_us = std::llround(summary.delay_frames * 1e6 / static_cast<double>(spec.rate));
        measurement.recorded_delay_frames = summary.delay_frames - static_cast<double>(spec.shift);
        measurement.recorded_delay_us =
            std::llround(measurement.recorded_delay_frames * 1e6 / static_cast<double>(spec.rate));
        measurement.inverted = summary.inverted;
        measurement.heard_inverted = summary.heard_inverted;
        measurement.strength = summary.strength;
        measurement.clarity = summary.clarity;
        measurement.clear = summary.clear;
        measurement.windows = summary.windows;
        measurement.stereo_cancels = summary.first_stereo_cancels || summary.second_stereo_cancels;
        measurement.sum_level_db = summary.sum_db;
        measurement.has_level = summary.has_sum;
        measurement.bands = summary.bands;
        measurement.curve_requested = spec.curveRequested;
        if (summary.first_stereo_cancels) result.tracks[spec.fromTrack].stereo_cancels = true;
        if (summary.second_stereo_cancels) result.tracks[spec.toTrack].stereo_cancels = true;
        const auto step = static_cast<double>(std::max<std::size_t>(1, specs.size()));
        if (spec.curveRequested) {
            auto& bank = bank_for(spec.rate);
            const auto base = 0.8 + 0.2 * static_cast<double>(index) / step;
            const auto span = 0.2 / step;
            const auto report = [&](double fraction) {
                if (progress) progress(base + span * std::clamp(fraction, 0.0, 1.0));
            };
            measurement.curve = measure_phase_curve(bank[spec.fromTrack], bank[spec.toTrack], spec.rate, spec.intervals,
                                                    summary, stop, progress ? std::function<void(double)>(report) : std::function<void(double)>{});
        }
        pair.measurements.push_back(std::move(measurement));
        if (progress)
            progress(0.8 + 0.2 * static_cast<double>(index + 1) / step);
    }
    std::ranges::stable_sort(result.pairs, [](const PhasePairResult& first, const PhasePairResult& second) {
        const auto a = phase_pair_worst_level_db(first), b = phase_pair_worst_level_db(second);
        if (a.has_value() != b.has_value()) return a.has_value();
        if (a && *a != *b) return *a < *b;
        if (first.from != second.from) return first.from.value < second.from.value;
        return first.to.value < second.to.value;
    });
    if (progress) progress(1.0);
    return result;
}

} // namespace kj
