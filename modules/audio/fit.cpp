#include <kj/fit.hpp>

#include "occurrences.hpp"
#include "production_render.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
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
    auto& tempo = report.tempo;
    tempo.project_bpm = tempo_at(project.tempos, item.start) / 1000.0;
    const auto context = sample_context(*asset);
    auto heard = analyze_sample({asset->content->samples(), rate, asset->metadata.channels, {item.offset, item.offset + item.frames}}, context, stop);
    tempo.candidates = std::move(heard.tempos);
    auto grid = context.grid;
    if (request.milli_bpm) {
        tempo.basis = FitTempoBasis::requested;
        tempo.bpm = request.milli_bpm / 1000.0;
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
    plan_tempo(tempo, project, item, *asset, grid);
    if (tempo.basis >= FitTempoBasis::requested && tempo.stretch) {
        tempo.applied = true;
        item.stretch = *tempo.stretch;
        if (tempo.start) item.start = *tempo.start;
        item.fade_in = std::min(item.fade_in, played_frames(item));
        item.fade_out = std::min(item.fade_out, played_frames(item) - item.fade_in);
    }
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
    sound = {};

    // Notes that sound as written are exact. Everything else is heard.
    const auto others = without(changed, item.id, request.base);
    std::map<TrackId, std::vector<FitNote>> written;
    const auto occurrences = source_occurrences(others, 1'000'000, stop, nullptr, report.ticks);
    for (const auto& track : others.tracks) {
        const auto* provider = audio_only(track.instrument) ? nullptr : devices.resolve(track.instrument);
        if (!provider || !provider->written_pitch || !track.regions.empty() || !provider->written_pitch(track.instrument)) continue;
        auto& notes = written[track.id];
        const auto found = occurrences.find(track.id);
        if (found == occurrences.end()) continue;
        const auto seconds = [&](std::int64_t tick) {
            const auto at = std::clamp(Tick{tick}, report.ticks.start, report.ticks.end);
            return static_cast<double>(report.clock->frame(at).value - report.first_frame) / listening_rate;
        };
        for (const auto& [source, start] : found->second)
            for (const auto& note : source->notes) {
                const auto from = seconds(start.value + note.data.start.value), to = seconds(start.value + note.data.start.value + note.data.duration.value);
                if (to > from) notes.push_back({from, to, static_cast<double>(note.data.pitch), note.data.velocity / 127.0, track.id.value});
            }
    }
    struct Heard {
        FitSound sound;
        double level{};
    };
    std::map<TrackId, Heard> tracks;
    render_tracks(others, report.ticks, devices, domain, [&](TrackId track, double at, std::span<const float> audio) {
        auto& entry = tracks[track];
        const SampleView view{audio, listening_rate, 1, {0, audio.size()}};
        entry.level = std::max(entry.level, level_of(audio));
        if (written.contains(track)) hear_fit_partials(entry.sound, view, at, stop);
        else hear_fit(entry.sound, view, at, false, track.value, 1, stop);
    }, stop);
    for (auto& [id, entry] : tracks)
        if (const auto known = written.find(id); known != written.end()) {
            entry.sound.notes = std::move(known->second);
            for (const auto& note : entry.sound.notes) entry.sound.tuning_x += (note.end - note.start) * note.strength;
        }
    double loudest = 0;
    for (const auto& [id, entry] : tracks)
        if (!entry.sound.notes.empty()) loudest = std::max(loudest, entry.level);
    for (auto& [id, entry] : tracks) {
        if (entry.sound.notes.empty() || !(entry.level > 0)) continue;
        const auto weight = std::clamp(1 + 20 * std::log10(entry.level / loudest) / quiet, 0.0, 1.0);
        if (weight <= 0) continue;
        report.tracks.push_back(id.value);
        auto& base = report.base;
        for (auto& note : entry.sound.notes) note.strength *= weight, base.notes.push_back(note);
        base.tuning_x += entry.sound.tuning_x * weight;
        base.tuning_y += entry.sound.tuning_y * weight;
        if (base.spectra.size() < entry.sound.spectra.size()) base.spectra.resize(entry.sound.spectra.size());
        for (std::size_t f = 0; f < entry.sound.spectra.size(); ++f)
            base.spectra[f].insert(base.spectra[f].end(), entry.sound.spectra[f].begin(), entry.sound.spectra[f].end());
    }
    constexpr std::size_t most_partials = 32;
    for (auto& frame : report.base.spectra) {
        std::ranges::sort(frame, std::ranges::greater{}, &FitPartial::amplitude);
        if (frame.size() > most_partials) frame.resize(most_partials);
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
    return report;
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
    out << "]}}";
}

} // namespace kj
