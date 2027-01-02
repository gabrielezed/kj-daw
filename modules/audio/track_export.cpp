#include <kj/output_name.hpp>
#include <kj/track_export.hpp>

#include "audio_encoder.hpp"
#include "occurrences.hpp"
#include "production_render.hpp"
#include "wave_writer.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <ranges>
#include <set>

namespace kj {
namespace {

bool active(const std::vector<Insert>& inserts, bool bypass) {
    return !std::ranges::empty(sounding(inserts, bypass));
}

bool rides_gain(const std::vector<Automation>& lanes) {
    return std::ranges::any_of(lanes, [](const Automation& lane) { return !lane.slot.value && lane.parameter == "gain"; });
}

// A send that is switched off brings nothing to its group.
bool sends_to(const Track& track, GroupId group) {
    const auto* send = find_send(track, group);
    return send && send->enabled;
}

std::set<TrackId> audible_tracks(const Project& project, const std::vector<TrackExportSkip>& silent) {
    std::set<TrackId> audible;
    for (const auto& track : project.tracks) audible.insert(track.id);
    for (const auto& item : silent) if (!item.group) audible.erase(TrackId{item.channel});
    return audible;
}

// Tracks with material of their own.
std::set<TrackId> playing_tracks(const Project& project) {
    std::set<TrackId> playing;
    for (const auto& [track, sources] : source_occurrences(project, playback_max_occurrences, {}))
        if (std::ranges::any_of(sources, [](const SourceOccurrence& item) { return !item.source->notes.empty(); })) playing.insert(track);
    for (const auto& track : project.tracks) if (!track.regions.empty()) playing.insert(track.id);
    return playing;
}

// Whether the files add up to the mix: every sound is in one file, and what it passes outside its file is unchanged.
bool adds_up(const Project& project, const std::set<TrackId>& audible, const std::set<std::uint64_t>& written) {
    if (project.master_gain || active(project.master_inserts, project.master_effects_bypass) || rides_gain(project.master_automation)) return false;
    const auto audibility = track_audibility(project);
    const auto playing = playing_tracks(project);
    const auto passes = [](const Track& track) {
        return !track.mix.gain && !track.mix.pan && !active(track.inserts, track.effects_bypass) &&
            std::ranges::none_of(track.automation, [](const Automation& lane) { return !lane.slot.value && (lane.parameter == "gain" || lane.parameter == "pan"); });
    };
    // For each track, in preorder: a file that already holds it, and whether its sound reaches the master unchanged.
    std::map<std::uint64_t, bool> held, unchanged;
    for (const auto& group : project.groups) {
        held[group.id.value] = written.contains(group.id.value);
        unchanged[group.id.value] = !group.gain && !active(group.inserts, group.effects_bypass) && !rides_gain(group.automation);
    }
    std::set<std::uint64_t> sent;
    for (std::size_t i = 0; i < project.tracks.size(); ++i) {
        const auto& track = project.tracks[i];
        const auto id = track.id.value, output = track.output.value;
        if (!audible.contains(track.id)) continue;
        for (const auto& send : track.sends) if (send.enabled) sent.insert(send.destination.value);
        const bool above = output && held.at(output), open = !output || unchanged.at(output);
        const bool here = written.contains(id);
        if (here && (above || !open)) return false;
        held[id] = here || above;
        unchanged[id] = open && audibility[i].carries && passes(track);
        // The parent's own material has no other file to be in.
        if (!held[id] && playing.contains(track.id)) return false;
    }
    return std::ranges::none_of(sent, [&](std::uint64_t group) { return !written.contains(group); });
}

// What the files need of the project: no solo and nothing after the last capture point.
Project capture_project(const Project& project, const TrackExportOptions& options) {
    auto result = project;
    result.master_inserts.clear();
    result.master_automation.clear();
    const auto drop_inserts = [](auto& owner) {
        owner.inserts.clear();
        std::erase_if(owner.automation, [](const Automation& lane) { return lane.slot.value != 0; });
    };
    for (auto& track : result.tracks) {
        track.mix.solo = false;
        if (!options.after) drop_inserts(track);
    }
    if (!options.after) for (auto& group : result.groups) drop_inserts(group);
    return result;
}

} // namespace

std::vector<std::uint64_t> default_export_channels(const Project& project) {
    std::vector<std::uint64_t> result;
    const auto audibility = track_audibility(project);
    const auto playing = playing_tracks(project);
    // A parent's file repeats its children, so it is chosen only for material of its own.
    for (std::size_t i = 0; i < project.tracks.size(); ++i)
        if (!audibility[i].carries || playing.contains(project.tracks[i].id)) result.push_back(project.tracks[i].id.value);
    for (const auto& group : project.groups) {
        const auto any = [&](auto feeds) { return std::ranges::any_of(project.tracks, feeds); };
        if (any([&](const Track& track) { return sends_to(track, group.id); }) &&
            !any([&](const Track& track) { return track.output == group.id; })) result.push_back(group.id.value);
    }
    return result;
}

std::vector<TrackExportSkip> external_midi_warnings(const Project& project, bool solo,
                                                    std::span<const TrackId> only,
                                                    std::span<const std::uint64_t> channels) {
    std::vector<TrackExportSkip> result;
    if (std::ranges::none_of(project.tracks, [](const auto& t) { return !t.midi_output.device.empty(); })) return result;
    const auto audible = track_audibility(project);
    const auto occurrences = source_occurrences(project, playback_max_occurrences, {});
    for (std::size_t i = 0; i < project.tracks.size(); ++i) {
        const auto& track = project.tracks[i];
        if (track.midi_output.device.empty() || audible[i].muted || (solo && audible[i].soloed_out)) continue;
        if (!only.empty() && std::ranges::find(only, track.id) == only.end()) continue;
        if (!channels.empty() && std::ranges::find(channels, track.id.value) == channels.end() &&
            std::ranges::find(channels, track.output.value) == channels.end()) continue;
        const auto found = occurrences.find(track.id);
        if (found == occurrences.end() || std::ranges::none_of(found->second, [](const auto& item) {
            return !item.source->notes.empty() || !item.source->controls.empty();
        })) continue;
        result.push_back({track.id.value, false, track.name,
                          audio_only(track.instrument) && track.regions.empty() ? "externalOnly" : "externalPartMissing"});
    }
    return result;
}

std::vector<TrackExportSkip> silent_channels(const Project& project) {
    auto playing = playing_tracks(project);
    auto unsoloed = project;
    for (auto& track : unsoloed.tracks) track.mix.solo = false;
    const auto audibility = track_audibility(unsoloed);
    for (const auto& track : project.tracks | std::views::reverse) // Children come after their parent.
        if (plays_into_parent(track) && playing.contains(track.id) && !track.mix.mute) playing.insert(track.parent);
    std::vector<TrackExportSkip> result;
    for (std::size_t i = 0; i < project.tracks.size(); ++i) {
        const auto& track = project.tracks[i];
        if (audibility[i].muted) result.push_back({track.id.value, false, track.name, "muted"});
        else if (!playing.contains(track.id)) result.push_back({track.id.value, false, track.name, "empty"});
    }
    const auto audible = audible_tracks(project, result);
    for (const auto& group : project.groups)
        if (std::ranges::none_of(project.tracks, [&](const Track& track) {
                return audible.contains(track.id) && (track.output == group.id || sends_to(track, group.id));
            }))
            result.push_back({group.id.value, true, group.name, "empty"});
    return result;
}

TrackExportPlan plan_track_export(const Project& project, const TrackExportOptions& options) {
    validate_wave_options(options.wave, true);
    if (options.wave.mono || options.wave.loop || has_wave_level_target(options.wave) || options.wave.true_peak_ceiling)
        throw Error(ErrorCode::invalid, "Mono output, loops and level targets apply to one mix, not separate tracks");
    if (options.wave.solo) throw Error(ErrorCode::invalid, "Separate tracks ignore Solo. Choose the tracks instead");
    if (!options.before && !options.after) throw Error(ErrorCode::invalid, "Choose files before effects, after effects or both");
    const auto channels = options.channels.empty() ? default_export_channels(project) : options.channels;
    const std::set<std::uint64_t> chosen(channels.begin(), channels.end());
    if (chosen.size() != channels.size()) throw Error(ErrorCode::invalid, "Name each track or group once");
    for (const auto id : chosen)
        if (std::ranges::find(project.tracks, TrackId{id}, &Track::id) == project.tracks.end() &&
            std::ranges::find(project.groups, GroupId{id}, &Group::id) == project.groups.end())
            throw Error(ErrorCode::missing, "Unknown track or group " + std::to_string(id));

    const auto silent = silent_channels(project);
    const auto digits = std::max<std::size_t>(2, std::to_string(project.tracks.size() + project.groups.size()).size());
    TrackExportPlan plan;
    std::set<std::uint64_t> written;
    std::size_t position = 0;
    const auto add = [&](std::uint64_t id, bool group, const std::string& name) {
        ++position; // In the whole project, so a track keeps its number in every export.
        if (!chosen.contains(id)) return;
        const auto skip = std::ranges::find(silent, id, &TrackExportSkip::channel);
        if (skip != silent.end() || (group && !options.after)) {
            plan.skipped.push_back(skip != silent.end() ? *skip : TrackExportSkip{id, group, name, "group"});
            return;
        }
        auto number = std::to_string(position);
        number.insert(0, digits - number.size(), '0');
        // The number keeps equal names apart, so the rest can be cut and cleaned freely.
        const auto part = file_name_part(name, 80);
        const std::string extension(audio_file_extension(options.wave.format));
        for (const bool before : {true, false}) {
            if (before ? !options.before || group : !options.after) continue;
            plan.files.push_back({id, group, before, name,
                                  number + ' ' + (part.empty() ? "" : part + ' ') + (before ? "(pre FX)" : "(post FX)") + extension});
            if (!before) written.insert(id);
        }
    };
    for (const auto& track : project.tracks) add(track.id.value, false, track.name);
    for (const auto& group : project.groups) add(group.id.value, true, group.name);
    if (plan.files.empty()) throw Error(ErrorCode::invalid, "None of the chosen tracks has sound to export");
    if (plan.files.size() > track_export_max_files)
        throw Error(ErrorCode::limit, "This export would write " + std::to_string(plan.files.size()) + " files. Choose fewer tracks, up to " +
                    std::to_string(track_export_max_files) + " files");
    plan.adds_up_to_mix = options.after && adds_up(project, audible_tracks(project, silent), written);
    return plan;
}

std::string describe_track_export(const TrackExportPlan& plan, const TrackExportOptions& options) {
    std::set<std::uint64_t> channels;
    bool groups{};
    for (const auto& file : plan.files) {
        channels.insert(file.channel);
        groups |= file.group;
    }
    const auto count = [](std::size_t number, const char* one, const char* many) { return std::to_string(number) + ' ' + (number == 1 ? one : many); };
    return count(plan.files.size(), "file", "files") + " from " +
           count(channels.size(), groups ? "track or group" : "track", groups ? "tracks and groups" : "tracks") +
           (options.before && options.after ? ", before and after effects" : options.before ? ", before effects" : ", after effects");
}

TrackExportResult export_tracks(const Project& source, const RenderConfig& config, const DeviceCatalog& devices,
                                const std::filesystem::path& folder, ExportControl& control, const TrackExportOptions& options,
                                const std::function<void(ExportProgress)>& progress) {
    validate_wave_options(options.wave, true, config.sample_rate);
    TrackExportResult result{plan_track_export(source, options), options, AtomicFolder::target(folder), config.sample_rate};
    const ExportSlot slot;
    const auto stop = control.stop_.get_token();
    const auto notify = [&](ExportStage stage, std::uint64_t completed = 0, std::uint64_t total = 0) {
        if (progress) progress({stage, completed, total});
        check_audio_stop(stop);
    };
    notify(ExportStage::preparing);
    const auto project = capture_project(source, options);
    auto settings = config;
    settings.production_stereo = true;
    if (options.wave.tail != WaveTail::automatic) settings.tail = options.wave.tail != WaveTail::cut;
    auto render = prepare_production_render(project, settings, devices, false, stop);
    TailFollower tail(render, options.wave, settings);

    struct Signal {
        TrackExportFile& file;
        std::size_t node;      // As MixScratch numbers its captured signals, or past them for a silent file.
        std::uint64_t latency; // How far the signal trails the arrangement where it is captured.
        BoundedTailSink sink;
        std::uint64_t written{};
        Signal(TrackExportFile& target, std::size_t source_node, std::uint64_t delay, StagedFile& staged,
               const TrackExportOptions& choices, unsigned rate, std::uint64_t frames, std::size_t index,
               std::size_t max_mem_frames)
            : file(target), node(source_node), latency(delay),
              sink(make_audio_encoder(staged, choices.wave, rate, frames, 2 * target.channel + target.before),
                   staged.staging_directory() / ("tail-" + std::to_string(index) + ".spill"), max_mem_frames) {}
    };
    const auto file_bytes = staging_space_bytes(options.wave, config.sample_rate, tail.longest);
    AtomicFolder output(result.folder, file_bytes * result.plan.files.size());
    const auto ram_frames = std::clamp<std::size_t>(
        (16 * 1024 * 1024) / (8 * std::max<std::size_t>(1, result.plan.files.size())), 8 * 1024, 512 * 1024);
    const auto channels = render.plan.tracks.size(), nodes = channels + render.mix.groups.size();
    std::vector<std::unique_ptr<Signal>> signals; // Each sink holds its own encoder and bounded hold-back.
    for (std::size_t file_index = 0; file_index < result.plan.files.size(); ++file_index) {
        auto& file = result.plan.files[file_index];
        std::size_t node = nodes;
        std::uint64_t latency{};
        if (file.group) {
            const auto index = static_cast<std::size_t>(std::ranges::find(render.mix.groups, GroupId{file.channel}, &GroupMix::id) - render.mix.groups.begin());
            node = channels + index;
            latency = render.mix.groups[index].input_latency + render.mix.groups[index].chain_latency;
        } else if (const auto track = std::ranges::find(render.plan.tracks, TrackId{file.channel}); track != render.plan.tracks.end()) {
            node = static_cast<std::size_t>(track - render.plan.tracks.begin());
            latency = file.before ? render.mix.routes[node].input_latency : render.mix.routes[node].chain_latency;
        }
        signals.push_back(std::make_unique<Signal>(file, node, latency, output.add(file.file_name, file_bytes), options,
                                                   config.sample_rate, tail.longest, file_index, ram_frames));
    }

    std::vector<StereoBlock> after(options.after ? nodes : 0), before(options.before ? nodes : 0);
    const StereoBlock silence{};
    const auto write = [&](std::uint64_t first, std::size_t count) {
        for (auto& item : signals) {
            auto& signal = *item;
            // The part of the block that carries arrangement frames of this export.
            const auto begin = render.start + signal.latency;
            const auto from = std::max(first, begin), to = std::min(first + count, begin + tail.longest);
            if (from >= to) continue;
            const auto& block = signal.node >= nodes ? silence : (signal.file.before ? before : after)[signal.node];
            const auto at = static_cast<std::size_t>(from - first), size = static_cast<std::size_t>(to - from);
            const auto left = std::span(block.left).subspan(at, size), right = std::span(block.right).subspan(at, size);
            for (std::size_t i = 0; i < size; ++i) {
                const double l = std::abs(left[i]), r = std::abs(right[i]), peak = std::max(l, r);
                signal.file.over_range += (l > 1.0) + (r > 1.0);
                signal.file.peak = std::max(signal.file.peak, peak);
                // The longest sounding file sets the length of all.
                if (peak >= tail.threshold) tail.sounding_end = std::max(tail.sounding_end, signal.written + i + 1);
            }
            signal.sink.push(left, right, tail.guaranteed_end(), stop);
            signal.written += size;
        }
        const auto guaranteed = tail.guaranteed_end();
        for (auto& item : signals) item->sink.flush_up_to(guaranteed, stop);
    };
    notify(ExportStage::rendering, 0, tail.frames);
    std::uint64_t last_report{};
    process_production_mix(render, playback_block, stop, [&](std::span<const float> left, std::span<const float>) {
        tail.completed += left.size();
        if (tail.completed - last_report >= 4096 || tail.completed == tail.frames) {
            notify(ExportStage::rendering, tail.completed, std::max(tail.completed, tail.frames));
            last_report = tail.completed;
        }
    }, {after, write, before}, [&] { return tail.ringing(); });
    notify(ExportStage::finalizing, tail.completed, tail.completed);

    const auto ending = tail.finish();
    result.frames = ending.frames;
    result.start_frame = render.start;
    result.trimmed_frames = ending.trimmed;
    result.effect_tail_frames = render.plan.effect_tail + ending.rung;
    result.effect_tail_truncated = ending.truncated;
    for (auto& signal : signals) signal->sink.finish(result.frames, stop);
    output.publish([&] { control.begin_publication(); });
    return result;
}

} // namespace kj
