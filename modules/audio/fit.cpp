#include <kj/fit.hpp>

#include "occurrences.hpp"
#include "production_render.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
#include <numbers>
#include <ostream>
#include <sstream>
#include <utility>

namespace kj {

namespace {

constexpr unsigned listening_rate = 44'100;
constexpr double part_seconds = 30;       // Of the base, analyzed at a time so that a long song fits in memory
constexpr double close_tempo = 0.003;     // Share of the length below which a stretch is not worth proposing
constexpr double close_start = 0.03;      // Seconds
constexpr double least_cents = 8;
constexpr double quiet = 40;              // dB under the loudest track at which a track no longer counts

AudioRegion& item_of(Project& project, AudioRegionId id, Track** owner = nullptr) {
    for (auto& track : project.tracks)
        for (auto& region : track.regions)
            if (region.id == id) {
                if (owner) *owner = &track;
                return region;
            }
    throw Error(ErrorCode::missing, "Audio item does not exist");
}

void silence(Track& track) {
    track.clips.clear();
    track.regions.clear();
}

// The tracks side by side, as they are heard now. A parent would otherwise repeat what its children play (ADR-091).
Project flattened(Project project) {
    const auto audibility = track_audibility(project);
    for (std::size_t i = 0; i < project.tracks.size(); ++i) {
        auto& track = project.tracks[i];
        track.mix.mute = audibility[i].muted || audibility[i].soloed_out || audibility[i].passes;
        track.mix.solo = false;
        if (plays_into_parent(track)) track.output = {};
    }
    return project;
}

// Only the item, at full level and heard even when its track is muted.
Project alone(Project project, AudioRegionId id) {
    Track* owner{};
    const auto item = item_of(project, id, &owner);
    for (auto& track : project.tracks) {
        silence(track);
        track.mix.solo = track.mix.mute = false;
    }
    project.pattern_placements.clear();
    owner->regions = {item};
    owner->regions.front().muted = false;
    owner->mix = {};
    std::erase_if(owner->automation, [](const Automation& lane) { return lane.slot.value == 0 && !lane.parameter.starts_with(instrument_lane_prefix); });
    return flattened(std::move(project));
}

// Everything else, or the chosen tracks as if they were soloed. The musician's own Solo does not count (ADR-073).
Project without(Project project, AudioRegionId id, std::span<const TrackId> base) {
    Track* owner{};
    const auto* item = &item_of(project, id, &owner);
    owner->regions.erase(owner->regions.begin() + (item - owner->regions.data()));
    for (auto& track : project.tracks) track.mix.solo = std::ranges::find(base, track.id) != base.end();
    return flattened(std::move(project));
}

// Renders a range and hands over each track as mono, in parts.
using Part = std::function<void(TrackId, double at, std::span<const float>)>;
void render_tracks(const Project& project, TickRange ticks, const DeviceCatalog& devices, ProcessorDomain* domain, const Part& part,
                   std::stop_token stop) {
    ticks.end = std::min(ticks.end, playback_extent(project));
    if (ticks.start >= ticks.end) return;
    RenderConfig config{listening_rate, ticks, true, domain};
    const auto render = prepare_production_render(project, config, devices, false, stop);
    struct Channel {
        std::vector<float> audio;
        std::uint64_t given{};
        bool sounding{};
    };
    const auto count = render.plan.tracks.size();
    std::vector<Channel> channels(count);
    std::vector<StereoBlock> outputs(count + render.mix.groups.size());
    constexpr auto size = static_cast<std::size_t>(part_seconds * listening_rate);
    const auto give = [&](std::size_t i) {
        auto& channel = channels[i];
        if (channel.sounding) part(render.plan.tracks[i], static_cast<double>(channel.given) / listening_rate, channel.audio);
        channel.given += channel.audio.size();
        channel.audio.clear();
        channel.sounding = false;
    };
    const ChannelObserver observer{outputs, [&](std::uint64_t first, std::size_t frames) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto begin = render.start + render.mix.routes[i].chain_latency, end = render.end + render.mix.routes[i].chain_latency;
            for (auto f = std::max(first, begin); f < std::min(first + frames, end); ++f) {
                const auto at = static_cast<std::size_t>(f - first);
                const auto sample = 0.5f * (outputs[i].left[at] + outputs[i].right[at]);
                channels[i].sounding = channels[i].sounding || sample != 0;
                channels[i].audio.push_back(sample);
                if (channels[i].audio.size() == size) give(i);
            }
        }
    }};
    process_production_mix(render, playback_block, stop, [](std::span<const float>, std::span<const float>) {}, observer);
    for (std::size_t i = 0; i < count; ++i)
        if (!channels[i].audio.empty()) give(i);
}

double level_of(std::span<const float> audio) {
    double sum = 0;
    for (const auto sample : audio) sum += static_cast<double>(sample) * sample;
    return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, audio.size())));
}

// How the recording can follow the project: the tempo, its half or its double, whichever changes its length least.
void plan_tempo(FitTempo& tempo, const Project& project, const AudioRegion& item, const AudioAsset& asset, std::optional<SampleGrid> grid) {
    if (tempo.pulse || !(tempo.bpm > 0)) return;
    double stretch = 0, times = 1;
    for (const auto multiple : {1.0, 0.5, 2.0}) {
        const auto value = tempo.bpm * multiple / tempo.project_bpm;
        if (stretch == 0 || std::abs(std::log2(value)) < std::abs(std::log2(stretch)) - 0.01) stretch = value, times = multiple;
    }
    const auto wanted = std::llround(stretch * unit_stretch);
    if (wanted < min_stretch || wanted > max_stretch) return;
    tempo.stretch = static_cast<std::uint32_t>(wanted);
    // Lengths within a few milliseconds per second stay as they are, so a loop that already fits is left alone.
    if (std::abs(static_cast<double>(wanted) / item.stretch - 1) < close_tempo) tempo.stretch = item.stretch;
    tempo.in_time = *tempo.stretch == item.stretch;
    if (!grid || item.reversed) return;
    const auto rate = asset.metadata.rate;
    const auto bar = grid->beats_per_bar * 60.0 * rate / (grid->bpm * times);
    auto line = static_cast<double>(grid->first_beat);
    line += std::ceil((static_cast<double>(item.offset) - line) / bar - 1e-6) * bar;
    const TempoIndex clock(project.tempos, rate);
    const MeterIndex meter(project.meters);
    const auto from = clock.frame(item.start).value;
    const auto into = static_cast<std::uint64_t>(std::llround((line - static_cast<double>(item.offset)) * *tempo.stretch / unit_stretch));
    const auto lands = clock.tick({from + into});
    auto target = meter.snap_bar(lands);
    while (target.value > 0 && clock.frame(target).value < into) target = meter.next_bar(target);
    const auto off = (static_cast<double>(clock.frame(target).value) - static_cast<double>(clock.frame(lands).value)) / rate;
    if (std::abs(off) < close_start) {
        tempo.start = item.start;
        return;
    }
    if (clock.frame(target).value < into) return;
    tempo.start = clock.tick({clock.frame(target).value - into});
    tempo.in_time = false;
}

std::string note_text(int note) {
    const auto key = sample_key_name((note % 12 + 12) % 12, SampleScale::major);
    return key.substr(0, key.find(' ')) + std::to_string(note / 12 - 1);
}

std::string decimal(double value, int places) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(places) << value;
    auto text = out.str();
    if (places > 0) {
        while (text.back() == '0') text.pop_back();
        if (text.back() == '.') text.pop_back();
    }
    return text;
}

std::string_view error_code_text(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::format: return "format";
    case ErrorCode::version: return "version";
    case ErrorCode::invalid: return "invalid";
    case ErrorCode::missing: return "missing";
    case ErrorCode::conflict: return "conflict";
    case ErrorCode::limit: return "limit";
    case ErrorCode::history: return "history";
    case ErrorCode::io: return "io";
    }
    return "invalid";
}

Project base_only(Project project, std::span<const TrackId> chosen_base) {
    for (auto& track : project.tracks)
        track.mix.solo = std::ranges::find(chosen_base, track.id) != chosen_base.end();
    return flattened(std::move(project));
}

Project alone_asset(const Project& project, const AudioAsset& asset, const AudioRegion& region) {
    const auto base_id = std::max(project.next_id, asset.id.value + 1);
    const TrackId carrier_id{base_id};
    const AudioRegionId region_id{base_id + 1};
    Project single{project.name, project.initial_tempo(), base_id + 2, {}};
    single.tempos = project.tempos;
    single.meters = project.meters;
    single.next_timing_id = project.next_timing_id;
    single.assets.push_back(asset);
    single.next_asset_id = std::max(project.next_asset_id, asset.id.value + 1);
    Track carrier{carrier_id, "Candidate", {}, audio_only_device};
    carrier.regions = {region};
    carrier.regions.front().id = region_id;
    carrier.regions.front().muted = false;
    single.tracks.push_back(std::move(carrier));
    return single;
}

struct PreparedBase {
    TickRange ticks{};
    std::shared_ptr<const TempoIndex> clock;
    std::uint64_t first_frame{};
    FitSound sound;
    std::vector<std::uint64_t> tracks;
    std::vector<float> audio;
};

PreparedBase prepare_base(const Project& others, TickRange range, const DeviceCatalog& devices,
                          ProcessorDomain* domain, std::stop_token stop) {
    PreparedBase prepared;
    prepared.ticks = range;
    prepared.clock = std::make_shared<const TempoIndex>(others.tempos, listening_rate);
    prepared.first_frame = prepared.clock->frame(range.start).value;
    const auto last_frame = prepared.clock->frame(range.end).value;
    if (last_frame > prepared.first_frame)
        prepared.audio.assign(static_cast<std::size_t>(last_frame - prepared.first_frame), 0.0f);

    std::map<TrackId, std::vector<FitNote>> written;
    const auto occurrences = source_occurrences(others, 1'000'000, stop, nullptr, range);
    for (const auto& track : others.tracks) {
        const auto* provider = audio_only(track.instrument) ? nullptr : devices.resolve(track.instrument);
        if (!provider || !provider->written_pitch || !track.regions.empty() || !provider->written_pitch(track.instrument)) continue;
        auto& track_notes = written[track.id];
        const auto found = occurrences.find(track.id);
        if (found == occurrences.end()) continue;
        const auto seconds = [&](std::int64_t tick) {
            const auto clamped = std::clamp(Tick{tick}, range.start, range.end);
            return static_cast<double>(prepared.clock->frame(clamped).value - prepared.first_frame) / listening_rate;
        };
        for (const auto& [source, start] : found->second)
            for (const auto& note : source->notes) {
                const auto from = seconds(start.value + note.data.start.value);
                const auto to = seconds(start.value + note.data.start.value + note.data.duration.value);
                if (to > from)
                    track_notes.push_back({from, to, static_cast<double>(note.data.pitch), note.data.velocity / 127.0, track.id.value});
            }
    }

    struct Heard {
        FitSound sound;
        double level{};
    };
    std::map<TrackId, Heard> heard_tracks;
    render_tracks(others, range, devices, domain, [&](TrackId track, double at, std::span<const float> audio) {
        auto& entry = heard_tracks[track];
        const SampleView view{audio, listening_rate, 1, {0, audio.size()}};
        entry.level = std::max(entry.level, level_of(audio));
        if (written.contains(track)) hear_fit_partials(entry.sound, view, at, stop);
        else hear_fit(entry.sound, view, at, false, track.value, 1, stop);
        const auto first_sample = static_cast<std::size_t>(std::llround(std::max(0.0, at) * listening_rate));
        if (first_sample + audio.size() > prepared.audio.size())
            prepared.audio.resize(first_sample + audio.size(), 0.0f);
        for (std::size_t idx = 0; idx < audio.size(); ++idx)
            prepared.audio[first_sample + idx] += audio[idx];
    }, stop);

    for (auto& [id, entry] : heard_tracks)
        if (const auto known = written.find(id); known != written.end()) {
            entry.sound.notes = std::move(known->second);
            for (const auto& note : entry.sound.notes) entry.sound.tuning_x += (note.end - note.start) * note.strength;
        }
    double loudest = 0;
    for (const auto& [id, entry] : heard_tracks)
        if (!entry.sound.notes.empty()) loudest = std::max(loudest, entry.level);
    for (auto& [id, entry] : heard_tracks) {
        if (entry.sound.notes.empty() || !(entry.level > 0)) continue;
        const auto weight = std::clamp(1 + 20 * std::log10(entry.level / loudest) / quiet, 0.0, 1.0);
        if (weight <= 0) continue;
        prepared.tracks.push_back(id.value);
        auto& dest = prepared.sound;
        for (auto& note : entry.sound.notes) note.strength *= weight, dest.notes.push_back(note);
        dest.tuning_x += entry.sound.tuning_x * weight;
        dest.tuning_y += entry.sound.tuning_y * weight;
        if (dest.spectra.size() < entry.sound.spectra.size()) dest.spectra.resize(entry.sound.spectra.size());
        for (std::size_t f = 0; f < entry.sound.spectra.size(); ++f)
            dest.spectra[f].insert(dest.spectra[f].end(), entry.sound.spectra[f].begin(), entry.sound.spectra[f].end());
    }
    constexpr std::size_t most_partials = 32;
    for (auto& frame : prepared.sound.spectra) {
        std::ranges::sort(frame, std::ranges::greater{}, &FitPartial::amplitude);
        if (frame.size() > most_partials) frame.resize(most_partials);
    }
    return prepared;
}

FitSound slice_fit_sound(const FitSound& src, double offset_sec, double dur_sec) {
    FitSound out;
    const double limit_sec = offset_sec + dur_sec;
    for (const auto& note : src.notes) {
        if (note.end <= offset_sec || note.start >= limit_sec) continue;
        const double s = std::max(0.0, note.start - offset_sec);
        const double e = std::min(dur_sec, note.end - offset_sec);
        if (e <= s) continue;
        out.notes.push_back({s, e, note.pitch, note.strength, note.track});
        const double w = (e - s) * note.strength;
        out.tuning_x += w * std::cos(2.0 * std::numbers::pi * note.pitch);
        out.tuning_y += w * std::sin(2.0 * std::numbers::pi * note.pitch);
    }
    const auto f0 = static_cast<std::size_t>(std::llround(std::max(0.0, offset_sec) * fit_spectra_per_second));
    const auto f1 = std::min(src.spectra.size(),
                             static_cast<std::size_t>(std::ceil(std::max(0.0, limit_sec) * fit_spectra_per_second)));
    if (f0 < f1) out.spectra.assign(src.spectra.begin() + static_cast<std::ptrdiff_t>(f0),
                                    src.spectra.begin() + static_cast<std::ptrdiff_t>(f1));
    return out;
}

void evaluate_against_base(const Project& project, FitReport& report, std::span<const float> sample_audio,
                           const PreparedBase& prepared_base, std::stop_token stop) {
    report.tracks = prepared_base.tracks;
    std::span<const float> base_audio = prepared_base.audio;
    if (report.ticks.start == prepared_base.ticks.start && report.ticks.end == prepared_base.ticks.end) {
        report.base = prepared_base.sound;
    } else {
        const auto start_frame = prepared_base.clock->frame(report.ticks.start).value;
        const auto end_frame = prepared_base.clock->frame(report.ticks.end).value;
        const auto frame_offset = start_frame > prepared_base.first_frame ? start_frame - prepared_base.first_frame : 0u;
        const auto frame_count = end_frame > start_frame ? end_frame - start_frame : 0u;
        const double offset_sec = static_cast<double>(frame_offset) / listening_rate;
        const double dur_sec = static_cast<double>(frame_count) / listening_rate;
        report.base = slice_fit_sound(prepared_base.sound, offset_sec, dur_sec);
        if (frame_offset < prepared_base.audio.size()) {
            const auto avail = std::min<std::size_t>(static_cast<std::size_t>(frame_count),
                                                     prepared_base.audio.size() - static_cast<std::size_t>(frame_offset));
            base_audio = std::span<const float>(prepared_base.audio).subspan(static_cast<std::size_t>(frame_offset), avail);
        } else {
            base_audio = {};
        }
    }

    report.accent = [meter = MeterIndex(project.meters), clock = report.clock, first = report.first_frame](double seconds) {
        // Notes start a little around the beat.
        const auto tick = clock->tick({first + static_cast<std::uint64_t>(std::max(0.0, seconds + 0.06) * listening_rate)});
        const auto place = meter.position(tick);
        const auto late = static_cast<double>(place.beat_tick) * 60'000.0 / clock->tempo_at(tick) / ticks_per_quarter;
        return late > 0.12 ? 1.0 : place.beat == 1 ? 1.3 : 1.1;
    };
    report.notes = compare_fit(report.sample, report.base, report.accent, stop);
    for (const auto& clash : report.notes.clashes) {
        report.clash_ticks.push_back(report.at(clash.start));
        report.clash_ticks.push_back(report.at(clash.end));
    }

    if (report.notes.answer == FitAnswer::not_assessable &&
        (report.notes.gap == FitGap::sample_unpitched || report.notes.gap == FitGap::base_unpitched)) {
        const auto beat_at = [clock = report.clock, first = report.first_frame](double seconds) {
            const auto tick = clock->tick({first + static_cast<std::uint64_t>(std::llround(std::max(0.0, seconds) * listening_rate))});
            return static_cast<double>(tick.value) / static_cast<double>(ticks_per_quarter);
        };
        const SampleView sample_view{sample_audio, listening_rate, 1, {0, sample_audio.size()}};
        const SampleView base_view{base_audio, listening_rate, 1, {0, base_audio.size()}};
        report.rhythm = compare_rhythm_fit(sample_view, base_view, beat_at, stop);
    }
}

void resolve_tempo_for_item(FitTempo& tempo, const Project& project, AudioRegion& item, const AudioAsset& asset,
                            unsigned requested_milli_bpm, std::stop_token stop) {
    tempo.project_bpm = tempo_at(project.tempos, item.start) / 1000.0;
    const auto context = sample_context(asset);
    const auto rate = asset.metadata.rate;
    auto heard = analyze_sample({asset.content->samples(), rate, asset.metadata.channels, {item.offset, item.offset + item.frames}}, context, stop);
    tempo.candidates = std::move(heard.tempos);
    auto grid = context.grid;
    if (requested_milli_bpm) {
        tempo.basis = FitTempoBasis::requested;
        tempo.bpm = requested_milli_bpm / 1000.0;
        if (grid && std::abs(grid->bpm - tempo.bpm) > 0.001) grid.reset(); // Its first beat belongs to another tempo.
        if (!grid)
            for (const auto& candidate : tempo.candidates)
                if (std::abs(candidate.bpm / tempo.bpm - 1) < 0.005) {
                    grid = SampleGrid{tempo.bpm, candidate.first_bar, candidate.beats_per_bar};
                    break;
                }
    } else if (grid) {
        tempo.basis = FitTempoBasis::confirmed;
        tempo.bpm = grid->bpm;
    } else {
        tempo.pulse = std::move(heard.pulse);
        if (!tempo.candidates.empty()) {
            tempo.basis = FitTempoBasis::proposed;
            tempo.bpm = tempo.candidates.front().bpm;
            tempo.confidence = tempo.candidates.front().confidence;
        }
    }
    plan_tempo(tempo, project, item, asset, grid);
    if (tempo.basis >= FitTempoBasis::requested && tempo.stretch) {
        tempo.applied = true;
        item.stretch = *tempo.stretch;
        if (tempo.start) item.start = *tempo.start;
        item.fade_in = std::min(item.fade_in, played_frames(item));
        item.fade_out = std::min(item.fade_out, played_frames(item) - item.fade_in);
    }
}

FitAnswer judge_shift(const FitShift& shift) {
    if (shift.clashes > 22.0 || shift.inside < 65.0) return FitAnswer::many_clashes;
    return shift.clashes < 10.0 && shift.inside >= 85.0 ? FitAnswer::fits : FitAnswer::some_clashes;
}

std::pair<int, double> pitch_rank_key(const SampleFit& sf) {
    const auto& now = sf.shifts[fit_reach];
    const auto best = sf.proposals.empty() ? now : sf.shifts[static_cast<std::size_t>(sf.proposals.front() + fit_reach)];
    const double best_val = best.score - 0.5 * std::abs(best.semitones);
    if (sf.answer == FitAnswer::fits) return {4, now.score};
    if (!sf.proposals.empty() && judge_shift(best) == FitAnswer::fits) return {3, best_val};
    if (sf.answer == FitAnswer::some_clashes || (!sf.proposals.empty() && judge_shift(best) == FitAnswer::some_clashes))
        return {2, std::max(now.score, best_val)};
    return {1, std::max(now.score, best_val)};
}

std::pair<int, double> rhythm_rank_key(const RhythmFit& rf) {
    const int tier = rf.answer == RhythmFitAnswer::sits_well ? 3
                   : rf.answer == RhythmFitAnswer::crowded ? 2 : 1;
    return {tier, rf.score};
}

void write_rhythm(std::ostream& out, const std::optional<RhythmFit>& rhythm) {
    if (!rhythm) {
        out << "null";
        return;
    }
    constexpr std::array rhythm_answers{"sits-well", "crowded", "off-groove", "not-assessable"};
    constexpr std::array subdivisions{"none", "eighth", "sixteenth"};
    constexpr std::array band_names{"none", "low", "mid", "high"};
    const auto rounded = [](double value, double scale) { return std::round(value * scale) / scale; };
    const auto& r = *rhythm;
    out << "{\"kind\":\"rhythm\",\"answer\":\"" << rhythm_answers[static_cast<std::size_t>(r.answer)]
        << "\",\"score\":" << rounded(r.score, 10)
        << ",\"alignmentPercent\":" << rounded(r.alignment, 10)
        << ",\"subdivision\":\"" << subdivisions[static_cast<std::size_t>(r.subdivision)] << "\",\"sampleSwingPercent\":";
    if (r.sample_swing) out << rounded(*r.sample_swing, 10);
    else out << "null";
    out << ",\"baseSwingPercent\":";
    if (r.base_swing) out << rounded(*r.base_swing, 10);
    else out << "null";
    out << ",\"swingDifferencePercent\":";
    if (r.swing_difference) out << rounded(*r.swing_difference, 10);
    else out << "null";
    out << ",\"crowdingPercent\":" << rounded(r.crowding, 10) << ",\"crowdedBand\":";
    if (r.crowded_band == RhythmBand::none) out << "null";
    else out << '"' << band_names[static_cast<std::size_t>(r.crowded_band)] << '"';
    out << ",\"bands\":{\"low\":" << rounded(r.bands.low, 10) << ",\"mid\":" << rounded(r.bands.mid, 10)
        << ",\"high\":" << rounded(r.bands.high, 10) << "},\"sampleHits\":" << r.sample_hits
        << ",\"baseHits\":" << r.base_hits << ",\"reasons\":[";
    const char* comma = "";
    for (const auto& [code, text] : fit_rhythm_reasons(r))
        out << std::exchange(comma, ",") << "{\"code\":\"" << code << "\",\"text\":" << std::quoted(text) << '}';
    out << "]}";
}

} // namespace

SampleContext sample_context(const AudioAsset& asset) {
    SampleContext context;
    if (asset.tempo) context.grid = SampleGrid{asset.tempo->milli_bpm / 1000.0, asset.tempo->first_beat, asset.tempo->beats_per_bar};
    context.hints = sample_tempo_hints(asset.name, asset.content ? asset.content->container() : std::span<const std::uint8_t>{});
    return context;
}

FitReport::Change FitReport::change(int semitones) const {
    auto result = current;
    if (tempo.applied) {
        result.stretch = tempo.stretch.value_or(current.stretch);
        result.start = tempo.start.value_or(current.start);
    }
    const auto cents = notes.cents && std::abs(*notes.cents) >= least_cents ? static_cast<int>(std::lround(*notes.cents)) : 0;
    result.pitch = std::clamp(current.pitch + 100 * semitones + cents, -max_region_pitch, max_region_pitch);
    return result;
}

Tick FitReport::at(double seconds) const {
    return clock->tick({first_frame + static_cast<std::uint64_t>(std::llround(std::max(0.0, seconds) * listening_rate))});
}

FitReport fit_item(const Project& project, const FitRequest& request, const DeviceCatalog& devices, ProcessorDomain* domain, std::stop_token stop) {
    auto changed = project;
    Track* owner{};
    auto& item = item_of(changed, request.region, &owner);
    for (const auto id : request.base)
        if (std::ranges::find(project.tracks, id, &Track::id) == project.tracks.end()) throw Error(ErrorCode::missing, "Unknown track");
    const auto* asset = find_asset(project, item.asset);
    if (!asset || !asset->content) throw Error(ErrorCode::missing, "The audio of this item is unavailable; restore it first");
    const auto rate = asset->metadata.rate;
    if (played_frames(item) > std::uint64_t{rate} * fit_max_seconds)
        throw Error(ErrorCode::limit, "Compare at most " + std::to_string(fit_max_seconds) + " seconds. Split the item first");

    FitReport report;
    report.region = request.region;
    report.asset = item.asset;
    report.current = {item.stretch, item.pitch, item.start};
    resolve_tempo_for_item(report.tempo, project, item, *asset, request.milli_bpm, stop);
    report.stretch = item.stretch;
    report.pitch = item.pitch;
    report.ticks = {item.start, region_end(changed, item)};
    report.clock = std::make_shared<const TempoIndex>(project.tempos, listening_rate);
    report.first_frame = report.clock->frame(item.start).value;

    // The item as it plays, whole: a phrase cut in two would hide where its notes lie.
    std::vector<float> sound;
    render_tracks(alone(changed, item.id), report.ticks, devices, domain, [&](TrackId track, double at, std::span<const float> audio) {
        if (track != owner->id) return;
        sound.resize(static_cast<std::size_t>(std::llround(at * listening_rate)));
        sound.insert(sound.end(), audio.begin(), audio.end());
    }, stop);
    if (!sound.empty()) hear_fit(report.sample, {sound, listening_rate, 1, {0, sound.size()}}, 0, true, owner->id.value, 1, stop);

    const auto others = without(changed, item.id, request.base);
    const auto prepared_base = prepare_base(others, report.ticks, devices, domain, stop);
    evaluate_against_base(project, report, sound, prepared_base, stop);
    return report;
}

FitCandidatesReport fit_candidates(const Project& project, const FitCandidatesRequest& request, const DeviceCatalog& devices,
                                   ProcessorDomain* domain, std::stop_token stop) {
    check_audio_stop(stop);
    if (request.assets.empty()) throw Error(ErrorCode::invalid, "Choose at least one recording to compare");
    if (request.assets.size() > fit_max_candidates)
        throw Error(ErrorCode::limit, "Compare at most " + std::to_string(fit_max_candidates) + " recordings at once");
    if (request.start.value < 0 || request.start.value >= max_tick)
        throw Error(ErrorCode::invalid, "Invalid start tick");
    if (request.milli_bpm && (request.milli_bpm < min_tempo || request.milli_bpm > max_tempo))
        throw Error(ErrorCode::invalid, "Tempo must lie between 10 and 999 BPM, or be 0 for the confirmed one");
    for (const auto id : request.base)
        if (std::ranges::find(project.tracks, id, &Track::id) == project.tracks.end()) throw Error(ErrorCode::missing, "Unknown track");

    struct Pending {
        std::size_t input_index{};
        const AudioAsset* asset{};
        AudioRegion item{};
        FitReport report{};
    };

    FitCandidatesReport out;
    out.start = request.start;
    std::vector<Pending> valid;
    std::vector<FitCandidateResult> failed;
    const auto clock = std::make_shared<const TempoIndex>(project.tempos, listening_rate);

    for (std::size_t i = 0; i < request.assets.size(); ++i) {
        check_audio_stop(stop);
        const auto asset_id = request.assets[i];
        const auto* asset = find_asset(project, asset_id);
        try {
            if (!asset) throw Error(ErrorCode::missing, "Audio asset does not exist");
            if (!asset->content) throw Error(ErrorCode::missing, "The audio of this recording is unavailable; restore it first");
            if (asset->metadata.frames == 0) throw Error(ErrorCode::invalid, "The recording has no audio frames");
            const auto rate = asset->metadata.rate;
            if (asset->metadata.frames > std::uint64_t{rate} * fit_max_seconds)
                throw Error(ErrorCode::limit, "Compare at most " + std::to_string(fit_max_seconds) + " seconds per recording");

            AudioRegion item{AudioRegionId{1}, asset_id, request.start, 0, asset->metadata.frames};
            FitReport report;
            report.region = AudioRegionId{0};
            report.asset = asset_id;
            report.current = {item.stretch, item.pitch, item.start};
            resolve_tempo_for_item(report.tempo, project, item, *asset, request.milli_bpm, stop);
            if (played_frames(item) > std::uint64_t{rate} * fit_max_seconds)
                throw Error(ErrorCode::limit, "Compare at most " + std::to_string(fit_max_seconds) + " seconds per recording");
            const auto end_tick = region_end(project, item);
            if (end_tick <= item.start || end_tick.value > max_tick)
                throw Error(ErrorCode::limit, "The recording extends past the maximum project length");
            report.stretch = item.stretch;
            report.pitch = item.pitch;
            report.ticks = {item.start, end_tick};
            report.clock = clock;
            report.first_frame = clock->frame(item.start).value;
            valid.push_back({i, asset, item, std::move(report)});
        } catch (const Error& err) {
            failed.push_back({asset_id, asset ? asset->name : std::string{}, FitCandidateKind::error,
                              std::nullopt, std::nullopt, std::string(error_code_text(err.code)), err.what()});
        }
    }

    struct Scored {
        std::size_t input_index{};
        int tier{};
        double score{};
        FitCandidateResult result{};
    };
    std::vector<Scored> pitched_group, rhythm_group, unassessed_group;

    if (!valid.empty()) {
        TickRange union_ticks = valid.front().report.ticks;
        for (const auto& entry : valid) {
            union_ticks.start = std::min(union_ticks.start, entry.report.ticks.start);
            union_ticks.end = std::max(union_ticks.end, entry.report.ticks.end);
        }
        const auto union_start_frame = clock->frame(union_ticks.start).value;
        const auto union_end_frame = clock->frame(union_ticks.end).value;
        if (union_end_frame - union_start_frame > std::uint64_t{listening_rate} * fit_max_seconds)
            throw Error(ErrorCode::limit, "The combined range of the candidates exceeds " + std::to_string(fit_max_seconds) + " seconds");

        // Render the base ONCE across the union range for all valid candidates (ADR-110).
        const auto base_project = base_only(project, request.base);
        const auto prepared_base = prepare_base(base_project, union_ticks, devices, domain, stop);

        for (auto& entry : valid) {
            check_audio_stop(stop);
            try {
                std::vector<float> sound;
                const auto solo_project = alone_asset(project, *entry.asset, entry.item);
                const auto carrier_id = solo_project.tracks.front().id;
                render_tracks(solo_project, entry.report.ticks, devices, domain,
                              [&](TrackId track, double at, std::span<const float> audio) {
                                  if (track != carrier_id) return;
                                  sound.resize(static_cast<std::size_t>(std::llround(at * listening_rate)));
                                  sound.insert(sound.end(), audio.begin(), audio.end());
                              }, stop);
                if (!sound.empty())
                    hear_fit(entry.report.sample, {sound, listening_rate, 1, {0, sound.size()}}, 0, true, 0, 1, stop);
                evaluate_against_base(project, entry.report, sound, prepared_base, stop);

                if (entry.report.notes.answer != FitAnswer::not_assessable) {
                    const auto [tier, score] = pitch_rank_key(entry.report.notes);
                    pitched_group.push_back({entry.input_index, tier, score,
                                             {entry.asset->id, entry.asset->name, FitCandidateKind::pitch,
                                              std::nullopt, std::move(entry.report), {}, {}}});
                } else if (entry.report.rhythm && entry.report.rhythm->answer != RhythmFitAnswer::not_assessable) {
                    const auto [tier, score] = rhythm_rank_key(*entry.report.rhythm);
                    rhythm_group.push_back({entry.input_index, tier, score,
                                            {entry.asset->id, entry.asset->name, FitCandidateKind::rhythm,
                                             std::nullopt, std::move(entry.report), {}, {}}});
                } else {
                    unassessed_group.push_back({entry.input_index, 0, 0.0,
                                                {entry.asset->id, entry.asset->name, FitCandidateKind::not_assessable,
                                                 std::nullopt, std::move(entry.report), {}, {}}});
                }
            } catch (const Error& err) {
                failed.push_back({entry.asset->id, entry.asset->name, FitCandidateKind::error,
                                  std::nullopt, std::nullopt, std::string(error_code_text(err.code)), err.what()});
            }
        }
    }

    const auto by_rank = [](const Scored& a, const Scored& b) {
        if (a.tier != b.tier) return a.tier > b.tier;
        if (a.score != b.score) return a.score > b.score;
        return a.input_index < b.input_index;
    };
    std::ranges::stable_sort(pitched_group, by_rank);
    std::ranges::stable_sort(rhythm_group, by_rank);
    out.mixed_kinds = !pitched_group.empty() && !rhythm_group.empty();

    for (std::size_t idx = 0; idx < pitched_group.size(); ++idx) {
        pitched_group[idx].result.rank = idx + 1;
        out.candidates.push_back(std::move(pitched_group[idx].result));
    }
    for (std::size_t idx = 0; idx < rhythm_group.size(); ++idx) {
        rhythm_group[idx].result.rank = idx + 1;
        out.candidates.push_back(std::move(rhythm_group[idx].result));
    }
    for (auto& entry : unassessed_group) out.candidates.push_back(std::move(entry.result));
    for (auto& entry : failed) out.candidates.push_back(std::move(entry));
    return out;
}

MusicalPosition fit_position(const MeterIndex& meter, Tick tick) {
    const auto place = meter.position(tick);
    const auto left = place.meter.beat_ticks() - place.beat_tick;
    return left <= place.meter.beat_ticks() / 8 ? meter.position({tick.value + left}) : place;
}

Project fit_preview(const Project& project, AudioRegionId id, const FitReport::Change& change, std::span<const TrackId> base) {
    auto result = project;
    Track* owner{};
    auto& item = item_of(result, id, &owner);
    item.stretch = change.stretch;
    item.pitch = change.pitch;
    item.start = change.start;
    item.muted = false;
    item.fade_in = std::min(item.fade_in, played_frames(item));
    item.fade_out = std::min(item.fade_out, played_frames(item) - item.fade_in);
    for (auto& track : result.tracks)
        track.mix.solo = !base.empty() && (track.id == owner->id || std::ranges::find(base, track.id) != base.end());
    return result;
}

std::vector<std::pair<std::string_view, std::string>> fit_reasons(const Project& project, const FitReport& report) {
    std::vector<std::pair<std::string_view, std::string>> result;
    const auto& tempo = report.tempo;
    const auto& notes = report.notes;
    const auto bpm = [](double value) { return decimal(value, 1) + " BPM"; };
    if (tempo.pulse)
        result.emplace_back("tempo-moves", "The recording moves between " + decimal(tempo.pulse->slowest, 0) + " and " +
                            bpm(tempo.pulse->fastest) + ". Cut it into phrases and give each its own length");
    else if (tempo.basis == FitTempoBasis::proposed)
        result.emplace_back("tempo-unconfirmed", "The recording may be at " + bpm(tempo.bpm) + ". Confirm its tempo to compare it in time");
    else if (tempo.basis != FitTempoBasis::none && !tempo.in_time)
        result.emplace_back("tempo-differs", "The recording is at " + bpm(tempo.bpm) + " and the project at " + bpm(tempo.project_bpm) +
                            (tempo.stretch ? ". It was compared at " + decimal(*tempo.stretch / 10'000.0, 1) + "% of its length"
                                           : ". No length from 25% to 400% brings them together"));
    switch (notes.gap) {
    case FitGap::sample_unpitched: result.emplace_back("sample-unpitched", "The item has no clear pitch, as drums and noise do not"); break;
    case FitGap::base_unpitched: result.emplace_back("base-unpitched", "Nothing with a clear pitch plays under the item"); break;
    case FitGap::apart: result.emplace_back("no-overlap", "The notes of the item and of the base hardly ever sound together"); break;
    case FitGap::none: break;
    }
    if (notes.answer == FitAnswer::not_assessable) return result;
    if (notes.cents && std::abs(*notes.cents) >= least_cents)
        result.emplace_back("tuning-differs", "The item sounds " + decimal(std::abs(*notes.cents), 0) + " cents " +
                            (*notes.cents < 0 ? "sharp" : "flat") + " against the base");
    const auto& now = notes.shifts[fit_reach];
    if (!notes.clashes.empty() && notes.answer != FitAnswer::fits) {
        const auto worst = std::ranges::max_element(notes.clashes, {}, [](const auto& c) { return c.strength * std::min(2.0, c.end - c.start); });
        const auto place = fit_position(MeterIndex(project.meters), report.clash_ticks[2 * static_cast<std::size_t>(worst - notes.clashes.begin())]);
        const auto track = std::ranges::find(project.tracks, TrackId{worst->track}, &Track::id);
        result.emplace_back("clashes", decimal(now.clashes, 0) + "% of the notes lie a semitone from the base. The clearest: " + note_text(worst->sample) +
                            " over " + note_text(worst->base) + (track == project.tracks.end() ? "" : " of " + track->name) + " at bar " +
                            std::to_string(place.bar) + ", beat " + std::to_string(place.beat));
    }
    if (now.inside < 85 && !notes.base_scales.empty())
        result.emplace_back("outside-scale", decimal(100 - now.inside, 0) + "% of the notes lie outside " +
                            sample_scale_names(notes.base_scales.front().root, notes.base_scales.front().harmonic_minor).front() +
                            " and the other scales of the base");
    if (notes.answer == FitAnswer::fits) result.emplace_back("fits", "The notes stay in the scales of the base and rarely clash");
    else if (notes.proposals.empty()) result.emplace_back("no-better-shift", "No transposition within six semitones sounds clearly better");
    else if (notes.close) result.emplace_back("close-alternatives", "Two transpositions fit about as well. Listen to both");
    return result;
}

std::vector<std::pair<std::string_view, std::string>> fit_rhythm_reasons(const RhythmFit& r) {
    std::vector<std::pair<std::string_view, std::string>> result;
    if (r.answer == RhythmFitAnswer::not_assessable) {
        if (r.sample_hits < 2)
            result.emplace_back("sample-no-hits", "No rhythmic hits were found in the item");
        else
            result.emplace_back("base-no-hits", "Too few rhythmic hits play under the item to compare groove");
        return result;
    }
    if (r.swing_difference && *r.swing_difference >= 6.0 && r.sample_swing && r.base_swing)
        result.emplace_back("swing-differs", "The item swings at " + decimal(*r.sample_swing, 0) + "% while the base swings at " +
                            decimal(*r.base_swing, 0) + "% (" + decimal(*r.swing_difference, 0) + "% apart)");
    if (r.alignment < 65.0)
        result.emplace_back("hits-off-groove", "Only " + decimal(r.alignment, 0) + "% of the hits line up with the base and pulse");
    if (r.crowding >= 55.0) {
        const auto band_label = r.crowded_band == RhythmBand::low ? "the low range (20-200 Hz)"
                              : r.crowded_band == RhythmBand::mid ? "the mid range (200-2500 Hz)"
                              : r.crowded_band == RhythmBand::high ? "the high range (above 2500 Hz)"
                              : "the same frequency range";
        result.emplace_back("band-crowding", decimal(r.crowding, 0) + "% of the item overlaps the base simultaneously, mostly in " + band_label);
    }
    if (r.answer == RhythmFitAnswer::sits_well) {
        std::string text = "Hits line up with the base (" + decimal(r.alignment, 0) + "%) with low frequency crowding (" +
                           decimal(r.crowding, 0) + "%)";
        if (r.swing_difference && r.sample_swing && r.base_swing)
            text += " and matching swing (" + decimal(*r.sample_swing, 0) + "% vs " + decimal(*r.base_swing, 0) + "%)";
        result.emplace_back("rhythm-sits-well", std::move(text));
    }
    return result;
}

void write_fit(std::ostream& out, const Project& project, const FitReport& report) {
    constexpr std::array bases{"none", "proposed", "requested", "confirmed"};
    constexpr std::array origins{"rhythm", "length", "file", "voice"};
    constexpr std::array answers{"fits", "some-clashes", "many-clashes", "not-assessable"};
    const auto rounded = [](double value, double scale) { return std::round(value * scale) / scale; };
    const auto flag = [](bool value) { return value ? "true" : "false"; };
    const auto& tempo = report.tempo;
    const auto& notes = report.notes;
    const MeterIndex meter(project.meters);
    const auto change = [&](const FitReport::Change& next) {
        out << "{\"stretch\":" << next.stretch << ",\"pitch\":" << next.pitch << ",\"start\":" << next.start.value << '}';
    };
    out << "{\"algorithm\":\"sample-fit\",\"version\":" << sample_fit_version << ",\"region\":\"" << report.region.value << "\",\"asset\":\""
        << report.asset.value << "\",\"startTick\":" << report.ticks.start.value << ",\"endTick\":" << report.ticks.end.value << ",\"current\":";
    change(report.current);
    out << ",\"tempo\":{\"basis\":\"" << bases[static_cast<std::size_t>(tempo.basis)] << "\",\"bpm\":";
    if (tempo.basis == FitTempoBasis::none) out << "null";
    else out << rounded(tempo.bpm, 1000);
    out << ",\"projectBpm\":" << rounded(tempo.project_bpm, 1000) << ",\"inTime\":" << flag(tempo.in_time) << ",\"compared\":" << flag(tempo.applied)
        << ",\"stretch\":";
    if (tempo.stretch) out << *tempo.stretch;
    else out << "null";
    out << ",\"start\":";
    if (tempo.start) out << tempo.start->value;
    else out << "null";
    out << ",\"variable\":";
    if (tempo.pulse)
        out << "{\"slowestBpm\":" << rounded(tempo.pulse->slowest, 10) << ",\"fastestBpm\":" << rounded(tempo.pulse->fastest, 10) << '}';
    else out << "null";
    out << ",\"candidates\":[";
    const char* comma = "";
    for (const auto& candidate : tempo.candidates)
        out << std::exchange(comma, ",") << "{\"bpm\":" << rounded(candidate.bpm, 1000) << ",\"confidence\":" << rounded(candidate.confidence, 10)
            << ",\"firstBarFrame\":" << candidate.first_bar << ",\"beatsPerBar\":" << candidate.beats_per_bar << ",\"origin\":\""
            << origins[static_cast<std::size_t>(candidate.origin)] << "\"}";
    out << "]},\"tuning\":{\"sampleCents\":" << rounded(notes.sample_tuning, 10) << ",\"baseCents\":" << rounded(notes.base_tuning, 10)
        << ",\"correctionCents\":";
    if (notes.cents) out << rounded(*notes.cents, 10);
    else out << "null";
    out << "},\"base\":{\"tracks\":[";
    comma = "";
    for (const auto track : report.tracks) out << std::exchange(comma, ",") << '"' << track << '"';
    out << "],\"scales\":[";
    comma = "";
    for (const auto& scale : notes.base_scales)
        out << std::exchange(comma, ",") << "{\"name\":\"" << sample_scale_names(scale.root, scale.harmonic_minor).front() << "\",\"insidePercent\":"
            << rounded(scale.inside, 10) << '}';
    out << "]},\"shifts\":[";
    comma = "";
    if (notes.answer != FitAnswer::not_assessable)
        for (const auto& shift : notes.shifts)
            out << std::exchange(comma, ",") << "{\"semitones\":" << shift.semitones << ",\"score\":" << rounded(shift.score, 10) << ",\"clashPercent\":"
                << rounded(shift.clashes, 10) << ",\"insidePercent\":" << rounded(shift.inside, 10) << ",\"roughnessPercent\":"
                << rounded(shift.roughness, 10) << '}';
    out << "],\"clashes\":{\"total\":" << notes.total_clashes << ",\"truncated\":" << flag(notes.total_clashes > notes.clashes.size()) << ",\"items\":[";
    comma = "";
    for (std::size_t i = 0; i < notes.clashes.size(); ++i) {
        const auto& clash = notes.clashes[i];
        const auto start = report.clash_ticks[2 * i];
        const auto place = fit_position(meter, start);
        out << std::exchange(comma, ",") << "{\"startTick\":" << start.value << ",\"endTick\":" << report.clash_ticks[2 * i + 1].value << ",\"bar\":" << place.bar
            << ",\"beat\":" << rounded(static_cast<double>(place.beat) + static_cast<double>(place.beat_tick) / static_cast<double>(place.meter.beat_ticks()), 100)
            << ",\"sampleNote\":" << clash.sample << ",\"baseNote\":" << clash.base << ",\"text\":\"" << note_text(clash.sample) << " over "
            << note_text(clash.base) << "\",\"track\":\"" << clash.track << "\",\"strength\":" << rounded(clash.strength, 1) << '}';
    }
    out << "]},\"advice\":{\"answer\":\"" << answers[static_cast<std::size_t>(notes.answer)] << "\",\"reasons\":[";
    comma = "";
    for (const auto& [code, text] : fit_reasons(project, report))
        out << std::exchange(comma, ",") << "{\"code\":\"" << code << "\",\"text\":" << std::quoted(text) << '}';
    out << "],\"closeAlternatives\":" << flag(notes.close) << ",\"proposals\":[";
    // The present pitch stays a proposal of its own while tempo or tuning still call for a change.
    comma = "";
    const auto propose = [&](int semitones) {
        const auto next = report.change(semitones);
        if (next == report.current) return;
        out << std::exchange(comma, ",") << "{\"semitones\":" << semitones << ",\"set\":";
        change(next);
        out << '}';
    };
    for (const auto semitones : notes.proposals) propose(semitones);
    if (notes.proposals.empty()) propose(0);
    out << "]},\"rhythm\":";
    write_rhythm(out, report.rhythm);
    out << '}';
}

void write_fit_candidates(std::ostream& out, const Project& project, const FitCandidatesReport& report) {
    constexpr std::array kind_names{"pitch", "rhythm", "not-assessable", "error"};
    out << "{\"algorithm\":\"sample-fit-candidates\",\"version\":" << sample_fit_version
        << ",\"startTick\":" << report.start.value
        << ",\"limit\":" << fit_max_candidates
        << ",\"mixedKinds\":" << (report.mixed_kinds ? "true" : "false") << ",\"note\":";
    if (report.mixed_kinds)
        out << "\"Pitched and rhythmic candidates are ranked separately within their own kind, not scored against each other\"";
    else
        out << "null";
    out << ",\"candidates\":[";
    const char* comma = "";
    for (const auto& candidate : report.candidates) {
        out << std::exchange(comma, ",") << "{\"asset\":\"" << candidate.asset.value
            << "\",\"name\":" << std::quoted(candidate.asset_name)
            << ",\"kind\":\"" << kind_names[static_cast<std::size_t>(candidate.kind)] << "\",\"rank\":";
        if (candidate.rank) out << *candidate.rank;
        else out << "null";
        out << ",\"reasons\":[";
        if (candidate.report) {
            std::vector<std::pair<std::string_view, std::string>> summary;
            if (candidate.kind == FitCandidateKind::rhythm && candidate.report->rhythm) {
                for (const auto& [code, text] : fit_reasons(project, *candidate.report))
                    if (code.starts_with("tempo-")) summary.emplace_back(code, text);
                for (const auto& item : fit_rhythm_reasons(*candidate.report->rhythm)) summary.push_back(item);
            } else {
                summary = fit_reasons(project, *candidate.report);
            }
            const char* rcomma = "";
            for (const auto& [code, text] : summary)
                out << std::exchange(rcomma, ",") << "{\"code\":\"" << code << "\",\"text\":" << std::quoted(text) << '}';
        }
        out << ']';
        if (candidate.kind == FitCandidateKind::error) {
            out << ",\"error\":{\"code\":" << std::quoted(candidate.error_code)
                << ",\"message\":" << std::quoted(candidate.error_message) << "},\"fit\":null";
        } else if (candidate.report) {
            out << ",\"error\":null,\"fit\":";
            write_fit(out, project, *candidate.report);
        } else {
            out << ",\"error\":null,\"fit\":null";
        }
        out << '}';
    }
    out << "]}";
}

} // namespace kj
