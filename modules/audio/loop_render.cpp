#include "loop_render.hpp"

#include "audio_encoder.hpp"
#include "production_render.hpp"
#include "production_wave.hpp"

#include <kj/atomic_file.hpp>
#include <kj/listening.hpp>
#include <kj/timing.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>

namespace kj {
namespace {

std::uint64_t checked_add(std::uint64_t a, std::uint64_t b, const char* what) {
    if (b > std::numeric_limits<std::uint64_t>::max() - a) throw Error(ErrorCode::limit, what);
    return a + b;
}

std::vector<Automation> wrap_automation(const std::vector<Automation>& lanes, Tick a, Tick b, std::int64_t base,
                                        std::uint64_t loop_ticks, std::int64_t first_pass, std::int64_t last_pass) {
    std::vector<Automation> result;
    result.reserve(lanes.size());
    for (const auto& lane : lanes) {
        std::vector<AutomationPoint> inside;
        for (const auto& point : lane.points)
            if (point.at >= a && point.at < b) inside.push_back(point);
        std::vector<AutomationPoint> wrapped;
        if (!inside.empty()) {
            const auto repeats = static_cast<std::size_t>(last_pass - first_pass + 1);
            if (inside.size() > max_automation_points / repeats)
                throw Error(ErrorCode::limit, "Loop automation exceeds the point limit");
            for (std::int64_t pass = first_pass; pass <= last_pass; ++pass) {
                for (const auto& point : inside) {
                    const auto at = base + (point.at.value - a.value) + pass * static_cast<std::int64_t>(loop_ticks);
                    if (at < 0 || at >= max_tick) throw Error(ErrorCode::limit, "Loop render moves automation past the timeline limit");
                    wrapped.push_back({Tick{at}, point.value, point.curve});
                }
            }
        } else if (!lane.points.empty()) {
            const auto value_at = [&](Tick at) {
                const auto next = std::ranges::upper_bound(lane.points, at.value, {}, [](const AutomationPoint& p) { return p.at.value; });
                if (next == lane.points.begin()) return lane.points.front().value;
                if (next == lane.points.end()) return lane.points.back().value;
                const auto& before = *std::prev(next);
                const auto share = static_cast<double>(at.value - before.at.value) / static_cast<double>(next->at.value - before.at.value);
                const auto progress = automation_progress(before.curve, share);
                return static_cast<int>(std::lround(before.value + progress * (next->value - before.value)));
            };
            const auto value = value_at(a);
            const auto end = base + static_cast<std::int64_t>(loop_ticks);
            if (end >= max_tick) throw Error(ErrorCode::limit, "Loop render moves automation past the timeline limit");
            wrapped.push_back({Tick{base}, value, 0});
            wrapped.push_back({Tick{end}, value, 0});
        }
        if (!wrapped.empty()) {
            std::ranges::sort(wrapped, {}, [](const AutomationPoint& p) { return p.at.value; });
            Automation lane_copy = lane;
            lane_copy.points = std::move(wrapped);
            result.push_back(std::move(lane_copy));
        }
    }
    return result;
}

} // namespace

LoopRenderLayout prepare_loop_render(const Project& source, const RenderConfig& config, unsigned passes, std::stop_token stop) {
    check_audio_stop(stop);
    if (!config.range) throw Error(ErrorCode::invalid, "Loop export requires a range or section");
    const auto a = config.range->start;
    const auto b = config.range->end;
    if (a.value < 0 || a >= b || b.value > max_tick)
        throw Error(ErrorCode::invalid, "Invalid loop range");
    const auto loop_ticks = static_cast<std::uint64_t>(b.value - a.value);
    if (!passes || passes > 2) throw Error(ErrorCode::invalid, "Invalid loop pass count");
    const auto tempo = std::span(source.tempos);
    if (tempo.empty()) throw Error(ErrorCode::invalid, "Loop export needs a tempo");
    const auto bpm = tempo_at(tempo, Tick{0});
    for (std::size_t i = 0; i < tempo.size(); ++i) {
        const auto& point = tempo[i];
        if (point.start >= b) break;
        if (point.milli_bpm != bpm)
            throw Error(ErrorCode::invalid, "Loop export needs a constant tempo from the start of the song");
        if (point.ramp && i + 1 < tempo.size() && tempo[i + 1].milli_bpm != point.milli_bpm)
            throw Error(ErrorCode::invalid, "Loop export needs a constant tempo from the start of the song");
    }
    const TempoIndex original_clock(tempo, config.sample_rate);
    const auto loop_frames = original_clock.frame(b).value - original_clock.frame(a).value;
    if (!loop_frames) throw Error(ErrorCode::invalid, "Loop range must contain at least one frame");
    const auto cap_frames = std::uint64_t{config.sample_rate} * render_max_preroll_seconds;
    const auto previous_passes = std::max<std::uint64_t>(1, (cap_frames + loop_frames - 1) / loop_frames);
    if (previous_passes > 100000) throw Error(ErrorCode::limit, "The loop is too short for its effects warm-up");
    const auto numerator = std::uint64_t{125} * config.sample_rate;
    const auto denominator = std::uint64_t{2} * bpm;
    const auto period_ticks = denominator / std::gcd(numerator, denominator);
    const auto needed_ticks = checked_add(0, previous_passes * loop_ticks, "Loop warm-up exceeds the timeline limit");
    std::uint64_t offset{};
    if (static_cast<std::uint64_t>(a.value) < needed_ticks) {
        const auto missing = needed_ticks - static_cast<std::uint64_t>(a.value);
        offset = ((missing + period_ticks - 1) / period_ticks) * period_ticks;
    }
    auto base_u = checked_add(static_cast<std::uint64_t>(a.value), offset, "Loop timeline exceeds the timeline limit");
    // Keep at least one full pre-roll before the pass start even after integer frame rounding.
    const auto frame_at = [&](std::uint64_t tick) {
        return (tick * 125u * config.sample_rate) / (2ull * bpm);
    };
    while (frame_at(base_u) < cap_frames) base_u = checked_add(base_u, period_ticks, "Loop timeline exceeds the timeline limit");
    const auto end_u = checked_add(base_u, static_cast<std::uint64_t>(passes) * loop_ticks, "Loop timeline exceeds the timeline limit");
    if (end_u >= static_cast<std::uint64_t>(max_tick))
        throw Error(ErrorCode::limit, "Loop timeline exceeds the timeline limit");
    const auto base = static_cast<std::int64_t>(base_u);
    const auto first_pass = -static_cast<std::int64_t>(previous_passes);
    const auto last_pass = static_cast<std::int64_t>(passes) - 1;

    LoopRenderLayout layout;
    layout.source_range = *config.range;
    layout.loop_frames = loop_frames;
    layout.config = config;
    layout.config.range = TickRange{Tick{base}, Tick{static_cast<std::int64_t>(end_u)}};
    layout.config.extent = layout.config.range->end;
    layout.config.tail = false;

    auto& project = layout.project;
    project = source;
    project.tempos = {TempoPoint{TempoPointId{1}, Tick{0}, bpm, false}};
    const auto meter = MeterIndex(source.meters).position(a).meter;
    project.meters = {MeterPoint{MeterPointId{2}, Tick{0}, meter}};
    project.next_timing_id = std::max<std::uint64_t>(project.next_timing_id, 3);

    const auto allocate = [&]() -> std::uint64_t {
        if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Loop render holds too many repeated items");
        return project.next_id++;
    };
    const auto allocate_source = [&]() -> SourceId {
        if (project.next_source_id > max_entity_id) throw Error(ErrorCode::limit, "Loop render holds too many repeated items");
        return SourceId{project.next_source_id++};
    };
    const auto mapped = [&](Tick start) { return base + (start.value - a.value); };
    const auto control_at = [](const std::vector<AutomationPoint>& points, std::int64_t at) -> int {
        if (points.empty()) return 0;
        const auto next = std::ranges::upper_bound(points, at, {}, [](const AutomationPoint& p) { return p.at.value; });
        if (next == points.begin()) return points.front().value;
        if (next == points.end()) return points.back().value;
        const auto& before = *std::prev(next);
        const auto share = static_cast<double>(at - before.at.value) / static_cast<double>(next->at.value - before.at.value);
        const auto progress = automation_progress(before.curve, share);
        return static_cast<int>(std::lround(before.value + progress * (next->value - before.value)));
    };

    // Repeats only the notes and controls whose absolute start falls inside the loop window. The filtered
    // source is shared by every pass, so a long source never overlaps itself.
    const auto loop_source = [&](const MidiSource& original, Tick occurrence, std::optional<MidiSource>& made) {
        made.reset();
        MidiSource copy;
        copy.id = allocate_source();
        copy.name = original.name;
        copy.length = Tick{static_cast<std::int64_t>(loop_ticks)};
        for (const auto& note : original.notes) {
            const auto at = occurrence.value + note.data.start.value;
            if (at < a.value || at >= b.value) continue;
            const auto start = at - a.value;
            if (note.data.duration.value > max_tick - start)
                throw Error(ErrorCode::limit, "Loop render moves a note past the timeline limit");
            auto next = note;
            next.id = NoteId{allocate()};
            next.data.start = Tick{start};
            copy.length.value = std::max(copy.length.value, start + note.data.duration.value);
            copy.notes.push_back(next);
        }
        for (const auto& lane : original.controls) {
            ControlLane next;
            next.control = lane.control;
            bool at_zero{};
            for (const auto& point : lane.points) {
                const auto at = occurrence.value + point.at.value;
                if (at < a.value || at >= b.value) continue;
                const auto offset = at - a.value;
                if (offset == 0) at_zero = true;
                next.points.push_back({Tick{offset}, point.value, point.curve});
            }
            if (!at_zero)
                next.points.insert(next.points.begin(), {Tick{0}, control_at(lane.points, a.value - occurrence.value), 0});
            std::ranges::sort(next.points, {}, [](const AutomationPoint& point) { return point.at.value; });
            copy.controls.push_back(std::move(next));
        }
        if (copy.notes.empty() && copy.controls.empty()) return;
        if (copy.length.value > max_tick)
            throw Error(ErrorCode::limit, "Loop render moves a note past the timeline limit");
        project.sources.push_back(copy);
        made = std::move(copy);
    };
    const auto add_clips = [&](std::vector<MidiClip>& destination, const std::optional<MidiSource>& source_copy,
                               const std::string& name) {
        if (!source_copy) return;
        for (std::int64_t pass = first_pass; pass <= last_pass; ++pass) {
            const auto start = base + pass * static_cast<std::int64_t>(loop_ticks);
            if (start < 0 || start >= max_tick || source_copy->length.value > max_tick - start)
                throw Error(ErrorCode::limit, "Loop render moves a clip past the timeline limit");
            destination.push_back({ClipId{allocate()}, name, Tick{start}, source_copy->length, source_copy->id});
        }
    };

    std::vector<std::vector<MidiClip>> loop_clips(project.tracks.size());
    for (std::size_t track_index = 0; track_index < source.tracks.size(); ++track_index) {
        check_audio_stop(stop);
        for (const auto& clip : source.tracks[track_index].clips) {
            std::optional<MidiSource> copy;
            loop_source(source_of(source, clip), clip.start, copy);
            add_clips(loop_clips[track_index], copy, clip.name);
        }
    }
    project.pattern_placements.clear();
    for (const auto& placement : source.pattern_placements) {
        check_audio_stop(stop);
        const auto* pattern = find_pattern(source, placement.pattern);
        if (!pattern) throw Error(ErrorCode::missing, "Placed pattern is unavailable");
        for (const auto& lane : pattern->lanes) {
            const auto track = std::ranges::find(project.tracks, lane.track, &Track::id);
            if (track == project.tracks.end())
                throw Error(ErrorCode::missing, "Pattern lane references a missing track");
            const auto* lane_source = find_source(source, lane.source);
            if (!lane_source) throw Error(ErrorCode::missing, "Pattern lane source is unavailable");
            std::optional<MidiSource> copy;
            loop_source(*lane_source, placement.start, copy);
            add_clips(loop_clips[static_cast<std::size_t>(track - project.tracks.begin())], copy, pattern->name);
        }
    }

    for (std::size_t track_index = 0; track_index < source.tracks.size(); ++track_index) {
        check_audio_stop(stop);
        auto& track = project.tracks[track_index];
        auto clips = std::move(loop_clips[track_index]);
        std::ranges::stable_sort(clips, {}, [](const MidiClip& c) { return c.start.value; });
        track.clips = std::move(clips);

        const auto& original = source.tracks[track_index];
        std::vector<AudioRegion> regions;
        for (const auto& region : original.regions) {
            if (region.start < a) {
                if (region_end(source, region) > a) {
                    const std::string warning =
                        "An audio item that starts before the loop range is not repeated; include its start in the range";
                    if (std::ranges::find(layout.warnings, warning) == layout.warnings.end())
                        layout.warnings.push_back(warning);
                }
                continue;
            }
            if (region.start >= b) continue;
            for (std::int64_t pass = first_pass; pass <= last_pass; ++pass) {
                const auto start = mapped(region.start) + pass * static_cast<std::int64_t>(loop_ticks);
                if (start < 0 || start >= max_tick)
                    throw Error(ErrorCode::limit, "Loop render moves an audio item past the timeline limit");
                auto copy = region;
                copy.id = AudioRegionId{allocate()};
                copy.start = Tick{start};
                regions.push_back(std::move(copy));
            }
        }
        std::ranges::stable_sort(regions, {}, [](const AudioRegion& r) { return r.start.value; });
        track.regions = std::move(regions);
        track.automation = wrap_automation(original.automation, a, b, base, loop_ticks, first_pass, last_pass);
    }
    for (std::size_t index = 0; index < source.groups.size(); ++index)
        project.groups[index].automation = wrap_automation(source.groups[index].automation, a, b, base, loop_ticks, first_pass, last_pass);
    project.master_automation = wrap_automation(source.master_automation, a, b, base, loop_ticks, first_pass, last_pass);
    if (project.next_id > max_entity_id + 1) throw Error(ErrorCode::limit, "Loop render holds too many repeated items");
    return layout;
}

WaveExportResult write_loop_wave(const Project& source, const RenderConfig& config, const DeviceCatalog& devices,
                                 const WaveExportOptions& options, ExportBuffering buffering, std::stop_token stop,
                                 const std::function<void(ExportStage, std::uint64_t, std::uint64_t)>& notify,
                                 const std::function<StagedFile&(std::uint64_t bytes)>& open,
                                 double gain_db, bool measure_only) {
    std::optional<Project> whole;
    if (!options.solo && any_solo(source)) whole = without_solo(source);
    const auto& project = whole ? *whole : source;
    const auto passes = measure_only ? 1u : 2u;
    auto layout = prepare_loop_render(project, config, passes, stop);
    const auto rate = config.sample_rate;
    const auto original_start_frame = TempoIndex(project.tempos, rate).frame(layout.source_range.start).value;
    const auto loop_frames = layout.loop_frames;
    const auto channels = options.mono ? 1u : 2u;
    auto render = prepare_production_render(layout.project, layout.config, devices, false, stop);
    const auto rendered_frames = render.end - render.start;
    const auto following_frames = passes > 1 && rendered_frames > loop_frames ? rendered_frames - loop_frames : std::uint64_t{0};
    const auto assets = asset_bytes(layout.project);
    StagedFile* staged{};
    std::unique_ptr<AudioFileEncoder> encoder;
    if (!measure_only) {
        auto& file = open(staging_space_bytes(options, rate, loop_frames));
        staged = &file;
        encoder = make_audio_encoder(file, options, rate, loop_frames, 0, buffering.wave_buffer_bytes);
    }

    notify(ExportStage::rendering, 0, loop_frames);
    WaveExportResult result{rate, channels, loop_frames, original_start_frame, render.work, 0, 0,
            render.plan.voices.size() + render.plan.processor_notes, schedule_bytes(render), wave_buffer_bytes,
            sizeof(MixScratch) + playback_block * 2 * (sizeof(float) + sizeof(std::int16_t)),
            assets.decoded, assets.encoded, render.mix.latency, render.plan.effect_tail, false};
    result.options = options;
    result.loop_frames = loop_frames;
    result.effect_tail_frames = 0;
    result.effect_tail_truncated = false;
    result.trimmed_frames = 0;
    result.loop_warnings = layout.warnings;

    std::optional<ListeningStream> meter;
    const bool measured = measure_only || has_wave_level_target(options) || options.true_peak_ceiling.has_value() ||
                          options.measure;
    const std::array analyzers{&listening_analyzer("loudness")};
    if (measured) meter.emplace(analyzers, rate, channels);

    const double gain = gain_db == 0.0 ? 1.0 : std::pow(10.0, gain_db / 20.0);
    const float gain_float = static_cast<float>(gain);
    std::vector<float> mono(playback_block), scaled_left(playback_block), scaled_right(playback_block);
    std::vector<float> meter_frame(playback_block * 2);
    std::vector<float> previous(playback_block * channels);
    std::fstream spill;
    std::uint64_t processed{};
    std::uint64_t written{};
    std::uint64_t last_report{};
    double boundary_step{};
    double pass_difference{};
    bool boundary_known{};
    float last_left{}, last_right{};

    if (staged) {
        spill.open(staged->staging_directory() / "loop-pass.spill", std::ios::in | std::ios::out | std::ios::trunc | std::ios::binary);
        if (!spill) throw Error(ErrorCode::io, "Cannot open the loop comparison scratch file");
    }

    const auto process_block = [&](std::span<const float> left, std::span<const float> right) {
        const auto count = left.size();
        std::span<const float> out_left = left, out_right = right;
        if (options.mono) {
            for (std::size_t i = 0; i < count; ++i) {
                float value = 0.5f * (left[i] + right[i]);
                if (gain_db != 0.0) value *= gain_float;
                mono[i] = value;
            }
            out_left = std::span(mono).first(count);
            out_right = {};
        } else if (gain_db != 0.0) {
            for (std::size_t i = 0; i < count; ++i) {
                scaled_left[i] = left[i] * gain_float;
                scaled_right[i] = right[i] * gain_float;
            }
            out_left = std::span(scaled_left).first(count);
            out_right = std::span(scaled_right).first(count);
        }
        const auto block_start = processed;
        for (std::size_t i = 0; i < count;) {
            const auto at = block_start + i;
            if (at < loop_frames) {
                const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(count - i, loop_frames - at));
                const auto l = out_left.subspan(i, take);
                const auto r = options.mono ? std::span<const float>{} : out_right.subspan(i, take);
                for (std::size_t j = 0; j < take; ++j) {
                    const double lv = std::abs(static_cast<double>(l[j]));
                    const double rv = options.mono ? 0.0 : std::abs(static_cast<double>(r[j]));
                    result.left_over_range += lv > 1.0;
                    result.right_over_range += rv > 1.0;
                    result.left_peak = std::max(result.left_peak, lv);
                    result.right_peak = std::max(result.right_peak, rv);
                }
                if (encoder) encoder->write(l, r, stop);
                if (meter) {
                    if (options.mono) {
                        meter->feed_float(l);
                    } else {
                        for (std::size_t j = 0; j < take; ++j) {
                            meter_frame[2 * j] = l[j];
                            meter_frame[2 * j + 1] = r[j];
                        }
                        meter->feed_float(std::span(meter_frame).first(take * 2));
                    }
                }
                if (spill.is_open() && passes > 1) {
                    previous.resize(take * channels);
                    for (std::size_t j = 0; j < take; ++j) {
                        previous[j * channels] = l[j];
                        if (channels == 2) previous[j * channels + 1] = r[j];
                    }
                    if (!spill.write(reinterpret_cast<const char*>(previous.data()),
                                     static_cast<std::streamsize>(previous.size() * sizeof(float))))
                        throw Error(ErrorCode::io, "Cannot write the loop comparison scratch file");
                }
                last_left = l.back();
                last_right = options.mono ? 0.0f : r.back();
                written += take;
                i += take;
            } else {
                if (passes < 2 || !spill.is_open() || at >= 2 * loop_frames) {
                    i = count;
                    continue;
                }
                const auto pass_position = at - loop_frames;
                const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(count - i, loop_frames - pass_position));
                if (!boundary_known) {
                    const float first_left = out_left[i];
                    const float first_right = options.mono ? 0.0f : out_right[i];
                    boundary_step = std::max(std::abs(static_cast<double>(first_left) - last_left),
                                             std::abs(static_cast<double>(first_right) - last_right));
                    boundary_known = true;
                }
                spill.flush();
                if (!spill.good()) throw Error(ErrorCode::io, "Cannot flush the loop comparison scratch file");
                if (pass_position == 0) spill.seekg(0, std::ios::beg);
                previous.resize(take * channels);
                if (!spill.read(reinterpret_cast<char*>(previous.data()),
                                static_cast<std::streamsize>(previous.size() * sizeof(float))))
                    throw Error(ErrorCode::io, "Cannot read the loop comparison scratch file");
                for (std::size_t j = 0; j < take; ++j) {
                    const auto l = out_left[i + j];
                    pass_difference = std::max(pass_difference, std::abs(static_cast<double>(l) - previous[j * channels]));
                    if (!options.mono) {
                        const auto r = out_right[i + j];
                        pass_difference = std::max(pass_difference, std::abs(static_cast<double>(r) - previous[j * channels + 1]));
                    }
                }
                i += take;
            }
        }
        processed += count;
        if (written != last_report && (written - last_report >= 4096 || written == loop_frames)) {
            notify(ExportStage::rendering, written, loop_frames);
            last_report = written;
        }
    };

    process_production_mix(render, buffering.block_frames, stop, process_block, {}, {});
    if (spill.is_open()) spill.close();
    notify(ExportStage::finalizing, loop_frames, loop_frames);

    if (meter) {
        const double sample_peak = std::max(result.left_peak, result.right_peak);
        for (const auto& measure : meter->finish({}).whole) {
            if (measure.name == "loudness.integratedLufs") result.loudness_lufs = measure.value;
            if (measure.name == "loudness.truePeakDbtp" && measure.value)
                result.true_peak_dbtp = std::max(*measure.value, sample_peak > 0 ? 20 * std::log10(sample_peak) : *measure.value);
        }
    }
    if (encoder) encoder->finish(loop_frames, stop);
    result.frames = loop_frames;
    result.loop_boundary_step = boundary_step;
    result.loop_pass_difference = pass_difference;
    if (!measure_only && passes == 2) {
        if (following_frames != loop_frames)
            result.loop_warnings.push_back("The following loop pass has " + std::to_string(following_frames) +
                                           " frames instead of " + std::to_string(loop_frames) +
                                           "; this loop length is not a whole number of frames at the tempo");
        if (pass_difference > 1e-5)
            result.loop_warnings.push_back("The following loop pass differs from the written pass by " +
                                           std::to_string(pass_difference) +
                                           "; free-running LFOs, modulation or a non-periodic processor may prevent a seamless repeat");
    }
    return result;
}

} // namespace kj
