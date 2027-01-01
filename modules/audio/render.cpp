#include <kj/render.hpp>

#include "occurrences.hpp"
#include "production_render.hpp"

#include <kj/memory_budget.hpp>
#include <kj/mix_pool.hpp>
#include <kj/wave_export.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <string_view>
#include <thread>

namespace kj {
namespace {

struct Voice {
    std::uint64_t begin;
    std::uint64_t end;
    unsigned pitch;
    unsigned velocity;
};

std::string format_seconds(std::uint64_t frames, unsigned rate) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(1) << (static_cast<double>(frames) / static_cast<double>(rate));
    return out.str();
}

RenderLimitError limit_error(std::string name, std::string value, std::string threshold) {
    return {std::move(name), std::move(value), std::move(threshold)};
}

Project with_chosen_tracks(const Project& project, std::span<const TrackId> tracks) {
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        const auto id = tracks[i];
        if (std::ranges::find(tracks.first(i), id) != tracks.first(i).end())
            throw Error(ErrorCode::invalid, "Duplicate track");
        if (std::ranges::find(project.tracks, id, &Track::id) == project.tracks.end())
            throw Error(ErrorCode::missing, "Unknown track");
    }
    Project selected = project;
    for (auto& track : selected.tracks)
        track.mix.solo = std::ranges::find(tracks, track.id) != tracks.end();
    return selected;
}

} // namespace

Tick render_extent(const Project& project) {
    const auto content = playback_extent(project);
    if (content.value == 0) return content;
    const MeterIndex meter(project.meters);
    const auto pos = meter.position(content);
    Tick limit = (pos.beat == 1 && pos.beat_tick == 0) ? content : pos.bar_end;
    for (unsigned i = 0; i < render_trailing_bars; ++i) {
        const auto next = meter.next_bar(limit);
        if (next.value > max_tick || next <= limit) break;
        limit = next;
    }
    return std::min(limit, Tick{max_tick});
}

void require_render_extent(TickRange range, Tick extent) {
    if (range.end > extent)
        throw Error(ErrorCode::invalid, "Render range ends at tick " + std::to_string(range.end.value) +
                    ", past the project extent at tick " + std::to_string(extent.value));
}

void require_render_extent(TickRange range, const Project& project, std::optional<Tick> extent) {
    const auto content = extent.value_or(playback_extent(project));
    if (content.value == 0) {
        require_render_extent(range, content);
        return;
    }
    if (range.start >= content)
        throw Error(ErrorCode::invalid, "Render range starts at tick " + std::to_string(range.start.value) +
                    ", at or after the arrangement end at tick " + std::to_string(content.value));
    const auto allowed = std::max(render_extent(project), content);
    if (range.end > allowed)
        throw Error(ErrorCode::invalid, "Render range ends at tick " + std::to_string(range.end.value) +
                    ", past the allowed render extent at tick " + std::to_string(allowed.value) +
                    " (arrangement ends at tick " + std::to_string(content.value) + ")");
}

TickRange section_range(const Project& project, std::string_view name) {
    const auto& section = find_section(project, name);
    const auto content = playback_extent(project);
    if (section.start >= content)
        throw Error(ErrorCode::invalid, "The section \"" + section.name + "\" starts after the end of the arrangement");
    const Tick end{std::min(section.start.value + section.length.value, max_tick)};
    return {section.start, end};
}

std::uint64_t render_frame_budget(const RenderConfig& config, const TempoIndex& timing) {
    const auto limit = static_cast<std::uint64_t>(config.sample_rate) * render_max_seconds;
    if (!config.range) return limit;
    if (config.range->start.value < 0 || config.range->end.value > max_tick ||
        config.range->start >= config.range->end)
        throw Error(ErrorCode::invalid, "Invalid tick range");
    const auto start = timing.frame(config.range->start).value, end = timing.frame(config.range->end).value;
    if (start == end)
        throw Error(ErrorCode::invalid, "Render range must contain at least one frame");
    if (end - start > limit)
        throw limit_error("renderSeconds", format_seconds(end - start, config.sample_rate),
                          std::to_string(render_max_seconds));
    return end - start;
}

ReferenceSignal render_signal(const Project& project, const RenderConfig& config, const DeviceCatalog& devices,
                              std::stop_token stop) {
    if (config.production_stereo) return render_production_signal(project, config, devices, stop);
    const auto prepare = devices.historical().mono_note;
    if (!prepare) throw Error(ErrorCode::missing, "The historical mono instrument is unavailable");
    std::optional<Project> filtered;
    if (!config.tracks.empty()) filtered = with_chosen_tracks(project, config.tracks);
    const auto& active_project = filtered ? *filtered : project;
    const auto audibility = filtered ? track_audibility(active_project) : std::vector<TrackAudibility>{};
    const auto sample_rate = config.sample_rate;
    const TempoIndex timing{active_project.tempos, sample_rate};
    const auto budget = render_frame_budget(config, timing);
    const auto frame = [&](Tick tick) { return timing.frame(tick).value; };
    const auto extent = playback_extent(active_project);
    const auto ticks = config.range.value_or(TickRange{{}, extent});
    if (config.range) require_render_extent(ticks, active_project, config.extent);
    else require_render_extent(ticks, extent);
    const auto start = frame(ticks.start), end_frame = frame(ticks.end);
    if (end_frame - start > budget)
        throw limit_error("renderSeconds", format_seconds(end_frame - start, sample_rate),
                          std::to_string(render_max_seconds));
    std::uint64_t work = 0;
    std::vector<Voice> voices;
    const auto schedule = source_occurrences(active_project, 1'000'000, stop, nullptr, ticks);
    for (std::size_t track_index = 0; track_index < active_project.tracks.size(); ++track_index) {
        check_audio_stop(stop);
        if (filtered && (audibility[track_index].muted || audibility[track_index].soloed_out)) continue;
        const auto& track = active_project.tracks[track_index];
        const auto placements = schedule.find(track.id);
        if (placements == schedule.end()) continue;
        for (const auto& [source, offset] : placements->second) {
            check_audio_stop(stop);
            for (const auto& note : source->notes) {
                check_audio_stop(stop);
                const auto& data = note.data;
                const Tick position{offset.value + data.start.value};
                const auto begin = frame(position);
                const auto end = frame({position.value + data.duration.value});
                const auto first = std::max(begin, start), last = std::min(end, end_frame);
                if (first >= last) continue;
                work += last - first;
                if (work > render_max_note_frames)
                    throw limit_error("noteFrames", std::to_string(work), std::to_string(render_max_note_frames));
                voices.push_back({begin, end, data.pitch, data.velocity});
            }
        }
    }

    std::vector<float> mix(static_cast<std::size_t>(end_frame - start), 0.0f);
    for (const auto& voice : voices) {
        check_audio_stop(stop);
        const auto note = prepare({sample_rate, voice.pitch, voice.velocity, voice.end - voice.begin});
        const auto first = std::max(start, voice.begin) - voice.begin;
        const auto last = std::min(end_frame, voice.end) - voice.begin;
        for (auto offset = first; offset < std::min(last, note.frames);) {
            check_audio_stop(stop);
            const auto count = std::min<std::uint64_t>(4096, std::min(last, note.frames) - offset);
            note.add(offset, std::span(mix).subspan(static_cast<std::size_t>(voice.begin + offset - start),
                                                   static_cast<std::size_t>(count)));
            offset += count;
        }
    }
    ReferenceSignal result{{sample_rate, {}}, ticks, start, work, 0};
    result.audio.mono.reserve(mix.size());
    for (std::size_t index = 0; index < mix.size(); ++index) {
        if (index % 4096 == 0) check_audio_stop(stop);
        const auto sample = mix[index];
        result.over_range_samples += sample < -1.0f || sample > 1.0f;
        result.audio.mono.push_back(static_cast<std::int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767)));
    }
    return result;
}

OfflineAudio render_reference(const Project& project, const DeviceCatalog& devices, unsigned sample_rate) {
    validate(project);
    return render_signal(project, {sample_rate, {}}, devices).audio;
}

ReferenceSignal render_production_signal(const Project& project, const RenderConfig& config,
                                         const DeviceCatalog& devices, std::stop_token stop) {
    const auto render = prepare_production_render(project, config, devices, true, stop);
    ReferenceSignal signal{{config.sample_rate, {}, {}, true}, render.ticks, render.start, render.work, 0};
    signal.audio.stereo.reserve(static_cast<std::size_t>((render.end - render.start) * 2));
    // Match production exports (TailFollower): only report a truncated tail when a full render reached
    // the declared tail limit while audio was still audible there. An explicit range cut is not truncated.
    const bool keeps_tail = config.tail.value_or(!config.range);
    const double silence_threshold = std::pow(10.0, wave_silence_min_db / 20.0);
    std::uint64_t completed{}, sounding_end{};
    std::uint64_t left_over{}, right_over{};
    process_production_mix(render, playback_block, stop, [&](std::span<const float> left, std::span<const float> right) {
        const auto write_offset = signal.audio.stereo.size();
        signal.audio.stereo.resize(write_offset + left.size() * 2);
        for (std::size_t i = 0; i < left.size(); ++i) {
            const float l = left[i], r = right[i];
            left_over += l < -1.0f || l > 1.0f;
            right_over += r < -1.0f || r > 1.0f;
            if (std::max(std::abs(static_cast<double>(l)), std::abs(static_cast<double>(r))) >= silence_threshold)
                sounding_end = completed + i + 1;
            signal.audio.stereo[write_offset + 2 * i] = quantize_pcm16(l);
            signal.audio.stereo[write_offset + 2 * i + 1] = quantize_pcm16(r);
        }
        completed += left.size();
    });
    signal.left_over_range = left_over;
    signal.right_over_range = right_over;
    signal.over_range_samples = left_over + right_over;
    signal.compensation_frames = render.mix.latency;
    signal.effect_tail_frames = render.plan.effect_tail;
    const auto quiet_window = std::uint64_t{config.sample_rate} * wave_ring_silence_seconds;
    const bool ringing = sounding_end > 0 && completed < sounding_end + quiet_window;
    signal.effect_tail_truncated = keeps_tail && render.plan.effect_tail_truncated && ringing;
    return signal;
}

namespace {
// Recordings left out for lack of room in memory and for temporary files are on the disk, so the amounts help more than "unavailable".
void require_loaded_recordings(const Project& project) {
    if (std::ranges::none_of(project.assets, [](const AudioAsset& asset) {
            return asset.availability() == AssetAvailability::resource_limit;
        })) return;
    std::map<std::string_view, std::uint64_t> recordings;
    for (const auto& asset : project.assets) recordings.emplace(asset.metadata.digest, audio_asset_memory(asset.metadata));
    std::uint64_t needed{};
    for (const auto& [digest, bytes] : recordings) needed += bytes;
    throw Error(ErrorCode::limit, "The recordings of this project need " + memory_text(needed) + ". " +
                memory_text(audio_memory_budget()) + " of memory are available, and the disk for temporary files has no room for the rest, so some are not loaded");
}
// Playback goes on without the audio of an effect, but an export of something else than the project must not happen (ADR-096).
void require_effect_audio(const Project& project, const PlaybackPlan& plan, const DeviceCatalog& devices) {
    const auto check = [&](std::uint64_t channel, const std::string& name, const std::vector<Insert>& inserts) {
        for (const auto& insert : inserts) {
            if (insert.state.audio_bindings.empty() ||
                std::ranges::none_of(plan.effect_lanes, [&](const auto& lane) { return lane->owner == channel && lane->slot == insert.id; })) continue;
            for (const auto& binding : insert.state.audio_bindings) {
                const auto* asset = find_asset(project, binding.asset);
                if (asset && asset->content) continue;
                require_loaded_recordings(project);
                const auto& descriptor = devices.effect_audio_binding(insert.state, binding.id);
                throw Error(ErrorCode::missing, "Production render requires the unavailable audio of " + std::string(descriptor.label) + " in " +
                            std::string(devices.processor_effect(insert.type)->name) + " on " + name + ". Restore it, or clear or bypass it");
            }
        }
    };
    for (const auto& track : project.tracks) check(track.id.value, "track \"" + track.name + '"', track.inserts);
    for (const auto& group : project.groups) check(group.id.value, "group \"" + group.name + '"', group.inserts);
    check(0, "the master", project.master_inserts);
}

// Takes the place of a plug-in while a render is only counted.
class StandIn final : public RetainedProcessor {
public:
    ProcessorTiming activate() override { return {}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {}
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

// Plug-ins run in a process of their own or need the thread of their host. Counting has neither.
bool hosted(const InstrumentProvider& provider) {
    const auto& owner = provider.affinity;
    return provider.isolated_processing || owner.construct || owner.activate || owner.deactivate || owner.destroy || owner.capture || owner.clear;
}

struct CountingDevices {
    std::vector<std::shared_ptr<const InstrumentProvider>> instruments; // The catalog borrows them.
    DeviceCatalog catalog;
};

// The devices of the project, where plug-ins are replaced by silent ones without delay or tail. Empty when the project has
// none. Must not outlive `devices`.
std::unique_ptr<const CountingDevices> without_processes(const Project& project, const DeviceCatalog& devices) {
    std::map<std::string_view, const InstrumentProvider*> instruments, effects;
    const auto use = [](auto& into, const InstrumentProvider* provider) { if (provider) into.emplace(provider->id, provider); };
    const auto inserts = [&](const std::vector<Insert>& chain, bool bypass) {
        for (const auto& insert : sounding(chain, bypass)) use(effects, devices.processor_effect(insert.type));
    };
    for (const auto& track : project.tracks) {
        use(instruments, devices.resolve(track.instrument));
        inserts(track.inserts, track.effects_bypass);
    }
    for (const auto& group : project.groups) inserts(group.inserts, group.effects_bypass);
    inserts(project.master_inserts, project.master_effects_bypass);
    const auto is_hosted = [](const auto& entry) { return hosted(*entry.second); };
    if (std::ranges::none_of(instruments, is_hosted) && std::ranges::none_of(effects, is_hosted)) return {};
    use(instruments, devices.find(devices.default_type()));
    use(instruments, devices.find(devices.historical().type));
    const auto counted = [](const InstrumentProvider& provider) {
        if (!hosted(provider)) return std::shared_ptr<const InstrumentProvider>(std::shared_ptr<const void>{}, &provider);
        auto copy = std::make_shared<InstrumentProvider>(provider);
        copy->affinity = {};
        copy->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<StandIn>(); };
        return std::shared_ptr<const InstrumentProvider>(std::move(copy));
    };
    // The default instrument may be a plug-in too, so the catalog starts with all of them.
    std::vector<std::shared_ptr<const InstrumentProvider>> owned;
    std::vector<const InstrumentProvider*> known;
    for (const auto& [id, provider] : instruments) known.push_back(owned.emplace_back(counted(*provider)).get());
    auto counting = std::make_unique<CountingDevices>(std::move(owned), DeviceCatalog(known, devices.default_type(), devices.historical()));
    for (const auto* effect : devices.effects()) counting->catalog.register_effect(*effect);
    for (const auto& [id, provider] : effects) counting->catalog.admit_effect(counted(*provider));
    return counting;
}

// With `counting`, plug-ins are stand-ins: the work is the least that the render can need, and a range offered instead must
// also leave room for the delay and the tails that the plug-ins may report.
ProductionRender prepare_render(const Project& project, const RenderConfig& config, const DeviceCatalog& devices,
                                bool retain_pcm, std::stop_token stop, bool counting) {
    check_audio_stop(stop);
    if (config.sample_rate < render_min_rate || config.sample_rate > render_max_rate)
        throw Error(ErrorCode::invalid, "Sample rate must lie between 8000 and 192000 Hz");
    if (config.range && (config.range->start.value < 0 || config.range->end.value > max_tick ||
                         config.range->start >= config.range->end))
        throw Error(ErrorCode::invalid, "Invalid tick range");
    std::optional<std::pair<Tick, Tick>> window;
    if (config.range) {
        window = {config.range->start, config.range->end};
        // A longer range is refused below. Its beginning is enough to tell what would fit.
        const TempoIndex clock(project.tempos, config.sample_rate);
        const auto most = clock.frame(config.range->start).value + std::uint64_t{config.sample_rate} * render_max_seconds;
        if (retain_pcm && clock.frame(config.range->end).value > most)
            window->second = std::max(clock.tick({most}), Tick{config.range->start.value + 1});
    }
    if (retain_pcm && config.tail)
        throw Error(ErrorCode::invalid, "A retained render cannot choose its tail");
    const bool tail = config.tail.value_or(!config.range);
    const auto until = config.range && tail ? std::optional{config.range->end} : std::nullopt;
    auto plan = retain_pcm ? prepare_retained_render(project, config.sample_rate, devices, stop, config.domain, window) :
                             prepare_playback(project, config.sample_rate, devices, stop, true, config.domain, {}, until);
    if (!plan.unavailable.empty()) require_loaded_recordings(project);
    if (!plan.unavailable.empty())
        throw Error(ErrorCode::missing, "Production render requires unavailable instruments or audio assets on " +
                    std::to_string(plan.unavailable.size()) + " arranged track(s)");
    require_effect_audio(project, plan, devices);
    auto mix = prepare_mix(project, plan, true);
    const auto budget = std::uint64_t{config.sample_rate} * (retain_pcm ? render_max_seconds : wave_export_max_seconds);
    const auto ticks = config.range.value_or(TickRange{{}, plan.length});
    if (config.range) require_render_extent(ticks, project, config.extent);
    else require_render_extent(ticks, config.extent.value_or(until ? playback_extent(project) : plan.length));
    // Effects keep sounding between the last material and the end of a range that extends past it.
    if (config.range || config.extent) plan.frames = std::max(plan.frames, plan.timing.frame(ticks.end).value);
    const auto start = plan.timing.frame(ticks.start).value;
    const auto end = tail ? plan.frames : plan.timing.frame(ticks.end).value;
    if (config.range && plan.timing.frame(ticks.end).value == start)
        throw Error(ErrorCode::invalid, "Render range must contain at least one frame");
    std::uint64_t work{};
    const auto work_limit = retain_pcm ? render_max_note_frames : wave_export_max_note_frames;
    std::uint64_t warm_start = start;
    // ADR-047: bound retained processor pre-roll to declared tails and active notes (clamped to
    // render_max_preroll_seconds) so late ranges do not pay for the entire prefix from frame zero.
    const std::uint64_t lanes = plan.processors.size() + plan.effect_lanes.size();
    if (lanes) {
        const auto cap = std::uint64_t{config.sample_rate} * render_max_preroll_seconds;
        const auto min_pre = std::uint64_t{config.sample_rate} * render_min_preroll_seconds;
        std::uint64_t need = std::max({plan.effect_tail, min_pre, mix.latency});
        for (const auto& track : plan.processors) {
            need = std::max(need, static_cast<std::uint64_t>(track.lane->tail));
            std::map<std::uint64_t, std::uint64_t> active_onsets;
            std::map<std::uint64_t, std::uint64_t> sustained_onsets;
            bool sustain_down = false;
            for (const auto& ev : track.events) {
                if (ev.frame >= start) break;
                if (ev.message.kind == ProcessorEventKind::note) {
                    if (ev.message.on) {
                        active_onsets[ev.message.occurrence] = ev.frame;
                    } else if (const auto it = active_onsets.find(ev.message.occurrence); it != active_onsets.end()) {
                        if (sustain_down) sustained_onsets[it->first] = it->second;
                        active_onsets.erase(it);
                    }
                } else if (ev.message.kind == ProcessorEventKind::controller && ev.message.pitch == 64u) {
                    const bool next_down = ev.message.velocity >= 64u;
                    if (sustain_down && !next_down) sustained_onsets.clear();
                    sustain_down = next_down;
                }
            }
            for (const auto& entry : active_onsets)
                if (start > entry.second) need = std::max(need, start - entry.second);
            for (const auto& entry : sustained_onsets)
                if (start > entry.second) need = std::max(need, start - entry.second);
        }
        const auto pre_roll = std::min(start, std::min(cap, need));
        warm_start = start - pre_roll;
        // Align to a playback block boundary so block-rate automation matches a render from zero.
        warm_start -= warm_start % playback_block;
    }
    // Compensated paths drain mix.latency frames beyond the emitted range.
    auto delay = mix.latency;
    const auto processor_work = [&](std::uint64_t last_frame) { return lanes * ((last_frame + delay) - warm_start); };
    const auto overlap = [&](std::uint64_t first, std::uint64_t last, std::uint64_t last_frame) {
        first = std::max(warm_start, first), last = std::min(last_frame, last);
        return last > first ? last - first : 0;
    };
    // The same start with an earlier end, when one passes every check below.
    const auto longest = [&]() -> std::optional<RenderLimitError::Fit> {
        if (counting) {
            delay = playback_max_compensation_frames;
            warm_start = start - std::min(start, std::uint64_t{config.sample_rate} * render_max_preroll_seconds);
            warm_start -= warm_start % playback_block;
        }
        const auto fits = [&](std::uint64_t last_frame) {
            auto total = processor_work(last_frame);
            for (const auto& region : plan.regions) total += overlap(region.begin, region.end, last_frame);
            for (const auto& voice : plan.voices) total += overlap(voice.begin, voice.tail_end, last_frame);
            return total <= work_limit;
        };
        auto low = start, high = std::min(end, start + budget);
        while (low < high) {
            const auto middle = high - (high - low) / 2;
            if (fits(middle)) low = middle;
            else high = middle - 1;
        }
        const auto last = std::min(plan.timing.tick({low}), ticks.end);
        if (last <= ticks.start || plan.timing.frame(last).value <= start) return {};
        return RenderLimitError::Fit{ticks.start.value, last.value};
    };
    const auto refuse = [&](std::string name, std::string value, std::string most) {
        const auto error = limit_error(std::move(name), std::move(value), std::move(most));
        if (retain_pcm) throw RenderLimitError(error, longest());
        throw error;
    };
    if (end - start > budget)
        refuse(retain_pcm ? "renderSeconds" : "exportSeconds", format_seconds(end - start, config.sample_rate),
               std::to_string(retain_pcm ? render_max_seconds : wave_export_max_seconds));
    work = processor_work(end);
    if (work > work_limit) refuse("processorFrames", std::to_string(work), std::to_string(work_limit));
    for (const auto& region : plan.regions) {
        work += overlap(region.begin, region.end, end);
        if (work > work_limit) refuse("regionFrames", std::to_string(work), std::to_string(work_limit));
    }
    for (const auto& voice : plan.voices) {
        check_audio_stop(stop);
        work += overlap(voice.begin, voice.tail_end, end);
        if (work > work_limit) refuse("noteFrames", std::to_string(work), std::to_string(work_limit));
    }
    auto ring_end = end;
    const auto cap = std::uint64_t{config.sample_rate} * playback_effect_tail_seconds;
    if (tail && !retain_pcm && !plan.effect_lanes.empty() && plan.effect_tail >= cap) {
        ring_end += std::min({std::uint64_t{config.sample_rate} * (wave_tail_max_seconds - playback_effect_tail_seconds),
                              budget - (end - start), (work_limit - work) / lanes});
        work += (ring_end - end) * lanes;
        plan.frames = std::max(plan.frames, ring_end); // The mix is silent after it.
    }
    return {std::move(plan), std::move(mix), ticks, start, end, work, warm_start, ring_end};
}

} // namespace

ProductionRender prepare_production_render(const Project& project, const RenderConfig& config,
                                           const DeviceCatalog& devices, bool retain_pcm, std::stop_token stop) {
    std::optional<Project> filtered;
    if (!config.tracks.empty()) filtered = with_chosen_tracks(project, config.tracks);
    const auto& active_project = filtered ? *filtered : project;
    // ADR-103: a plug-in can take seconds to load, so a render that cannot fit is refused before the first one starts.
    if (const auto counted = without_processes(active_project, devices)) {
        auto alone = config;
        alone.domain = nullptr;
        (void)prepare_render(active_project, alone, counted->catalog, retain_pcm, stop, true);
    }
    return prepare_render(active_project, config, devices, retain_pcm, stop, false);
}

namespace {
// Offline exports own a private pool for the duration of the call (never the live playback pool).
// Helpers use normal priority, so real-time live helpers still win when both run together; half the
// logical processors, capped at eight, matches the live pool's physical-core estimate.
unsigned production_mix_workers() noexcept {
    const auto processors = std::thread::hardware_concurrency();
    return std::clamp(processors ? processors / 2 : 1u, 1u, 8u);
}
} // namespace

void process_production_mix(const ProductionRender& render, std::size_t block_frames, std::stop_token stop,
    const std::function<void(std::span<const float>, std::span<const float>)>& consume, const ChannelObserver& observer,
    const StillRinging& ringing) {
    if (block_frames == 0 || block_frames > playback_block)
        throw Error(ErrorCode::invalid, "Invalid production block length");
    MixScratch scratch;
    scratch.outputs = observer.outputs;
    scratch.sources = observer.sources;
    std::array<float, playback_block> left{}, right{};
    const auto retained = !render.plan.processors.empty() || !render.plan.effect_lanes.empty();
    std::unique_ptr<MixPool> pool;
    if (const auto workers = production_mix_workers(); workers > 1) {
        prepare_mix_workers(render.mix, workers);
        MixPoolOptions options;
        options.workers = workers;
        options.realtime_priority = false;
        pool = std::make_unique<MixPool>(options);
    }
    // Mix output at frame F presents the arrangement at F - D. Consume [warm_start, end + D),
    // discard frames before start + D and emit exactly end - start.
    const auto delay = render.mix.latency;
    if (render.mix.compensation) render.mix.compensation->reset();
    const auto start = render.start + delay, end = render.end + delay;
    const auto last = ringing ? render.ring_end + delay : end;
    for (auto block = retained ? render.warm_start : start; block < last;) {
        check_audio_stop(stop);
        if (block >= end && !ringing()) break;
        const auto boundary = block < start ? start : block < end ? end : last;
        const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(block_frames, boundary - block));
        if (!mix_stereo(render.plan, render.mix, block, std::span(left).first(frames), std::span(right).first(frames),
                        scratch, {}, {}, nullptr, pool.get()))
            throw Error(ErrorCode::conflict, "A plug-in changed its latency during the render. Render again to use the new delay");
        for (const auto& track : render.plan.processors)
            if (track.lane->instance->processing_failed())
                throw Error(ErrorCode::io, "An instrument stopped responding during rendering. No output was published.");
        for (const auto& lane : render.plan.effect_lanes)
            if (lane->instance->processing_failed())
                throw Error(ErrorCode::io, "An effect stopped responding during rendering. No output was published.");
        if (observer.block) observer.block(block, frames);
        if (block < start) { block += frames; continue; }
        check_audio_stop(stop);
        consume(std::span(left).first(frames), std::span(right).first(frames));
        block += frames;
    }
}

ProductionLevels process_production_render(const ProductionRender& render, std::size_t block_frames,
    std::stop_token stop, const std::function<void(std::span<const std::int16_t>)>& consume,
    const ChannelObserver& observer) {
    ProductionLevels levels;
    std::array<std::int16_t, playback_block * 2> pcm;
    const auto quantize = [](float sample, std::uint64_t& over) {
        over += sample < -1.0f || sample > 1.0f;
        return quantize_pcm16(sample);
    };
    process_production_mix(render, block_frames, stop, [&](std::span<const float> left, std::span<const float> right) {
        for (std::size_t i = 0; i < left.size(); ++i) {
            pcm[2 * i] = quantize(left[i], levels.left_over);
            pcm[2 * i + 1] = quantize(right[i], levels.right_over);
        }
        consume(std::span(pcm).first(left.size() * 2));
    }, observer);
    return levels;
}

} // namespace kj
