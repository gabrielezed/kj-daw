#include <kj/api.hpp>
#include <kj/midi_file.hpp>
#include <kj/autosave.hpp>
#include <kj/persistence.hpp>
#include <kj/preset_library.hpp>
#include <kj/analysis.hpp>
#include <kj/channel_render.hpp>
#include <kj/listening.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/mix_graph.hpp>
#include <kj/project_diff.hpp>
#include <kj/combine.hpp>
#include <kj/project_plan.hpp>
#include <kj/queries.hpp>
#include <kj/script_project.hpp>
#include <kj/rendered_audio.hpp>
#include <kj/child_process.hpp>
#include <kj/composition.hpp>
#include <kj/media_services.hpp>
#include <kj/asset_media.hpp>
#include <kj/output_name.hpp>
#include <kj/song_versions.hpp>
#include <kj/track_export.hpp>
#include <kj/version_export.hpp>
#include <kj/wave_export.hpp>

#include "batch.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr auto usage =
    "kj-headless --version | discover | discover-production | discover-devices | discover-assets | discover-patterns | discover-routing\n"
    "kj-headless discover-analyzers\n"
    "kj-headless new OUTPUT NAME [--overwrite]\n"
    "kj-headless inspect PROJECT | validate PROJECT\n"
    "kj-headless recover PROJECT status|publish|keep-saved\n"
    "kj-headless recover PROJECT copy NEW_OUTPUT\n"
    "kj-headless list-autosaves\n"
    "kj-headless recover-autosave AUTOSAVE_ID NEW_OUTPUT\n"
    "kj-headless discard-autosave AUTOSAVE_ID\n"
    "kj-headless migrate PROJECT NEW_OUTPUT\n"
    "kj-headless versions PROJECT | checkpoint PROJECT NAME\n"
    "kj-headless diff PROJECT_A PROJECT_B\n"
    "kj-headless plan PROJECT DESCRIPTION.json [OUTPUT [--overwrite]]\n"
    "kj-headless batch DESCRIPTION.json [--jobs N] [--overwrite]\n"
    "kj-headless combine BASE OURS THEIRS [--take ENTITY[,ENTITY...]]\n"
    "kj-headless restore-version PROJECT CHECKPOINT | open-version PROJECT CHECKPOINT NEW_OUTPUT\n"
    "kj-headless variant PROJECT create NAME [CHECKPOINT] | select NAME | rename NAME NEW_NAME | remove NAME\n"
    "kj-headless query PROJECT KIND [NAME=VALUE...]\n"
    "kj-headless list-assets PROJECT [AFTER_ID LIMIT]\n"
    "kj-headless item-levels PROJECT\n"
    "kj-headless analyze-asset PROJECT ASSET_ID [START_FRAME END_FRAME] [--summary [OFFSET LIMIT]] [--cuts [OFFSET LIMIT]]\n"
    "kj-headless fit PROJECT REGION_ID [--base TRACK[,TRACK...]] [--bpm BPM]\n"
    "kj-headless fit-candidates PROJECT START_TICK ASSET[,ASSET...] [--base TRACK[,TRACK...]] [--bpm BPM]\n"
    "kj-headless device-query PROJECT TRACK OPERATION ARGUMENTS\n"
    "kj-headless insert-query PROJECT CHANNEL SLOT OPERATION ARGUMENTS\n"
    "kj-headless device-values PROJECT CHANNEL SLOT [FILTER]\n"
    "kj-headless device-value-for-text PROJECT CHANNEL SLOT PARAMETER TEXT\n"
    "kj-headless list-presets [DEVICE_TYPE]\n"
    "kj-headless save-preset PROJECT CHANNEL SLOT NAME\n"
    "kj-headless rename-preset PRESET_ID NAME\n"
    "kj-headless remove-preset PRESET_ID\n"
    "kj-headless library-folders | library-add-folder FOLDER | library-change-folder FOLDER NEW_FOLDER | library-remove-folder FOLDER\n"
    "kj-headless library-list [TEXT [FOLDER_NAME]]\n"
    "kj-headless library-add PROJECT ASSET_ID [NAME]\n"
    "kj-headless library-remove SOUND_ID\n"
    "kj-headless library-analyze [SOUND_ID] | library-set-tag SOUND_ID kind|sound|class|root|key|tempo [VALUE|none]\n"
    "kj-headless import-audio PROJECT WAV NAME [--report]\n"
    "kj-headless restore-audio PROJECT ASSET_ID WAV\n"
    "kj-headless import-midi PROJECT MIDI OUTPUT [--report] [--overwrite]\n"
    "kj-headless export-midi PROJECT MIDI\n"
    "kj-headless preview PROJECT BATCH [--report [--short]]\n"
    "kj-headless apply PROJECT BATCH OUTPUT [--short] [--overwrite]\n"
    "kj-headless script PROJECT SCRIPT.lua|saved:NAME OUTPUT [--args JSON] [--seed N] [--save NAME] [--report] [--overwrite]\n"
    "kj-headless script PROJECT SCRIPT.lua|saved:NAME --preview [--args JSON] [--seed N] [--save NAME]\n"
    "kj-headless discover-script\n"
    "kj-headless render PROJECT OUTPUT [--stereo | --mono] [--rate HZ] [--range START_TICK END_TICK | --section NAME] [--file-format wav|flac|ogg|mp3] [--format pcm16|pcm24|float32] [--quality 0..10] [--bitrate 128|192|256|320] [--dither] [--tail auto|full|trim|cut] [--silence-db DB] [--lufs LUFS | --peak DBFS] [--true-peak DBTP] [--loop] [--solo | --only-tracks ID[,ID...]] [--overwrite | --keep-both] [--report [--loudness]]\n"
    "kj-headless render PROJECT FOLDER --stereo --tracks all|ID[,ID...] [--effects before|after|both] [--rate HZ] [--range START_TICK END_TICK | --section NAME] [--file-format wav|flac|ogg|mp3] [--format pcm16|pcm24|float32] [--quality 0..10] [--bitrate 128|192|256|320] [--dither] [--tail auto|full|trim|cut] [--silence-db DB] [--keep-both] [--report]\n"
    "kj-headless render PROJECT FOLDER --stereo --versions suggested|all|VARIANT_ID[,VARIANT_ID...] [--rate HZ] [--range START_TICK END_TICK | --section NAME] [--file-format wav|flac|ogg|mp3] [--format pcm16|pcm24|float32] [--quality 0..10] [--bitrate 128|192|256|320] [--dither] [--tail auto|full|trim|cut] [--silence-db DB] [--keep-both] [--solo] [--report [--loudness]]\n"
    "kj-headless render-to-audio PROJECT TRACK|GROUP|master [--before-effects] [--range START_TICK END_TICK | --section NAME] [--items ITEM[,ITEM...]] [--cut-tail] [--rate HZ] [--name NAME] [--asset-only] [--mute-original] [--report]\n"
    "kj-headless analyze PROJECT [START_TICK END_TICK | --section NAME] [--stereo] [--only-tracks ID[,ID...]]\n"
    "kj-headless analyze PROJECT [START_TICK END_TICK | --section NAME] [--stereo] [--only-tracks ID[,ID...]] --analyzers all|ID[,ID...] [--bars] [--events] [--compare PROJECT_B | --stems TRACK[,TRACK...]]\n"
    "kj-headless analyze PROJECT [START_TICK END_TICK | --section NAME] --table all|mix|TRACK[,TRACK...] [--bars-per-section BARS] [--analyzers all|ID[,ID...]]\n"
    "kj-headless graph PROJECT\n"
    "kj-headless bench PROJECT [--workers N] [--block FRAMES]\n";

std::filesystem::path path(const std::string& value) {
    return std::filesystem::path(std::u8string(value.begin(), value.end()));
}

std::string utf8(const std::filesystem::path& value) {
    const auto text = value.u8string();
    return {text.begin(), text.end()};
}

bool same_file(const std::filesystem::path& first, const std::filesystem::path& second) {
    std::error_code error;
    if (std::filesystem::equivalent(first, second, error)) return true;
    return std::filesystem::weakly_canonical(first) == std::filesystem::weakly_canonical(second);
}

kj::Tick tick(const std::string& value) {
    kj::Tick result{};
    const auto* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result.value);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        throw kj::Error(kj::ErrorCode::invalid, "Invalid project tick");
    return result;
}

std::atomic_bool export_interrupt;
static_assert(std::atomic_bool::is_always_lock_free);

#ifdef _WIN32
BOOL WINAPI interrupt_export(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    export_interrupt = true;
    return TRUE;
}
#else
void interrupt_export(int) { export_interrupt.store(true, std::memory_order_relaxed); }
#endif

std::uint64_t number(const std::string& value) {
    std::uint64_t result{};
    const auto* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        throw kj::Error(kj::ErrorCode::invalid, "Expected an unsigned decimal number");
    return result;
}

double real_number(const std::string& value) {
    double result{};
    const auto* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result))
        throw kj::Error(kj::ErrorCode::invalid, "Expected a finite decimal number");
    return result;
}

// The console handler only sets a flag. The watcher requests cooperative stop.
std::jthread watch_interrupt(std::function<void()> cancel) {
#ifdef _WIN32
    if (!SetConsoleCtrlHandler(interrupt_export, TRUE))
        throw kj::Error(kj::ErrorCode::io, "Cannot register export cancellation");
#else
    if (std::signal(SIGINT, interrupt_export) == SIG_ERR)
        throw kj::Error(kj::ErrorCode::io, "Cannot register export cancellation");
#endif
    return std::jthread([cancel = std::move(cancel)](std::stop_token stop) {
        while (!stop.stop_requested() && !export_interrupt)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (export_interrupt) cancel();
    });
}

std::string decibels(const std::optional<double>& value) {
    std::ostringstream text;
    if (value) text << std::fixed << std::setprecision(2) << *value;
    else text << "null";
    return text.str();
}

void write_external_warnings(const std::vector<kj::TrackExportSkip>& warnings) {
    if (warnings.empty()) return;
    std::cout << ",\"externalMidiWarnings\":[";
    const char* separator = "";
    for (const auto& item : warnings) {
        std::cout << separator << "{\"trackId\":\"" << item.channel << "\",\"reason\":\"" << item.reason << "\"}";
        separator = ",";
    }
    std::cout << ']';
}

void write_track_report(const kj::TrackExportResult& result, const std::vector<kj::TrackExportSkip>& warnings) {
    using namespace kj;
    const auto& wave = result.options.wave;
    const auto truth = [](bool value) { return value ? "true" : "false"; };
    const auto kind = [](bool group) { return group ? "group" : "track"; };
    std::cout << std::setprecision(15) << "{\"renderer\":\"native-stereo\",\"rendererVersion\":1,\"sampleRate\":" << result.sample_rate
              << ",\"channels\":2,\"frames\":" << result.frames
              << ",\"durationSeconds\":" << static_cast<double>(result.frames) / result.sample_rate
              << ",\"startFrame\":" << result.start_frame << ",\"fileFormat\":\"" << audio_file_format_name(wave.format)
              << "\",\"format\":\"" << wave_samples_name(wave.samples) << '"';
    if (wave.format == AudioFileFormat::ogg)
        std::cout << ",\"quality\":" << wave.quality.value_or(vorbis_quality_default);
    if (wave.format == AudioFileFormat::mp3)
        std::cout << ",\"bitrateKbps\":" << wave.bitrate_kbps.value_or(mp3_bitrate_default_kbps);
    std::cout << ",\"dither\":" << truth(wave.dither) << ",\"tail\":\"" << wave_tail_name(wave.tail)
              << "\",\"trimmedFrames\":" << result.trimmed_frames << ",\"effectTailFrames\":" << result.effect_tail_frames
              << ",\"effectTailTruncated\":" << truth(result.effect_tail_truncated)
              << ",\"measurementsStage\":\"" << result.measurements_stage
              << "\",\"clippedSamples\":" << result.clipped_samples() << ",\"addsUpToMix\":" << truth(result.plan.adds_up_to_mix)
              << ",\"folderName\":" << json_quote(utf8(result.folder.filename())) << ",\"files\":[";
    const char* separator = "";
    for (const auto& file : result.plan.files) {
        std::cout << separator << "{\"fileName\":" << json_quote(file.file_name) << ",\"channelId\":\"" << file.channel << "\",\"kind\":\""
                  << kind(file.group) << "\",\"effects\":\"" << (file.before ? "before" : "after") << "\",\"peakDbfs\":"
                  << decibels(file.peak > 0 ? std::optional{20 * std::log10(file.peak)} : std::nullopt) << ",\"clippedSamples\":"
                  << (wave.format == AudioFileFormat::ogg || wave.format == AudioFileFormat::mp3 ||
                      wave.samples == WaveSamples::float32 ? 0 : file.over_range) << '}';
        separator = ",";
    }
    std::cout << "],\"skipped\":[";
    separator = "";
    for (const auto& skip : result.plan.skipped) {
        std::cout << separator << "{\"channelId\":\"" << skip.channel << "\",\"kind\":\"" << kind(skip.group) << "\",\"reason\":\""
                  << skip.reason << "\"}";
        separator = ",";
    }
    std::cout << ']';
    write_external_warnings(warnings);
    std::cout << "}\n";
}

void write_version_report(const kj::VersionExportResult& result, const std::vector<kj::TrackExportSkip>& warnings) {
    using namespace kj;
    const auto& wave = result.options;
    std::cout << std::setprecision(15) << "{\"renderer\":\"native-stereo\",\"rendererVersion\":1,\"sampleRate\":" << result.sample_rate
              << ",\"channels\":2,\"fileFormat\":\"" << audio_file_format_name(wave.format)
              << "\",\"format\":\"" << wave_samples_name(wave.samples) << '"';
    if (wave.format == AudioFileFormat::ogg) std::cout << ",\"quality\":" << wave.quality.value_or(vorbis_quality_default);
    if (wave.format == AudioFileFormat::mp3) std::cout << ",\"bitrateKbps\":" << wave.bitrate_kbps.value_or(mp3_bitrate_default_kbps);
    std::cout << ",\"dither\":" << (wave.dither ? "true" : "false") << ",\"tail\":\"" << wave_tail_name(wave.tail)
              << "\",\"clippedSamples\":" << result.clipped_samples()
              << ",\"folderName\":" << json_quote(utf8(result.folder.filename())) << ",\"files\":[";
    const char* separator = "";
    for (const auto& file : result.files) {
        const auto peak = std::max(file.result.left_peak, file.result.right_peak);
        std::cout << separator << "{\"fileName\":" << json_quote(file.file_name) << ",\"variantId\":\"" << file.id << "\",\"name\":"
                  << json_quote(file.name) << ",\"frames\":" << file.result.frames
                  << ",\"trimmedFrames\":" << file.result.trimmed_frames
                  << ",\"effectTailTruncated\":" << (file.result.effect_tail_truncated ? "true" : "false")
                  << ",\"peakDbfs\":" << decibels(peak > 0 ? std::optional{20 * std::log10(peak)} : std::nullopt);
        if (wave.measure)
            std::cout << ",\"truePeakDbtp\":" << decibels(file.result.true_peak_dbtp) << ",\"integratedLufs\":" << decibels(file.result.loudness_lufs);
        std::cout << ",\"clippedSamples\":" << file.result.clipped_samples() << '}';
        separator = ",";
    }
    std::cout << ']';
    write_external_warnings(warnings);
    std::cout << "}\n";
}

unsigned sample_rate(const std::string& value) {
    unsigned rate{};
    const auto* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, rate);
    if (parsed.ec != std::errc{} || parsed.ptr != end || rate < kj::render_min_rate || rate > kj::render_max_rate)
        throw kj::Error(kj::ErrorCode::invalid, "Sample rate must lie between 8000 and 192000 Hz");
    return rate;
}

std::vector<kj::TrackId> track_ids(std::string_view rest, std::size_t limit);

void render_file(const std::vector<std::string>& args, const kj::DeviceCatalog& devices) {
    using namespace kj;
    RenderConfig config;
    WaveExportOptions options;
    bool replace{}, keep_both{}, report{}, set_rate{}, set_file_format{}, set_format{}, set_quality{}, set_bitrate{}, set_tail{}, set_silence{};
    bool stereo_flag{}, mono_flag{}, set_lufs{}, set_peak{}, set_true_peak{}, loop_flag{};
    std::optional<std::string> section;
    std::optional<TrackExportOptions> tracks;
    std::optional<std::string> versions;
    bool set_effects{};
    for (std::size_t index = 3; index < args.size(); ++index) {
        const auto& option = args[index];
        if (option == "--tracks" && !tracks && args.size() - index >= 2) {
            tracks.emplace();
            const auto& list = args[++index];
            std::istringstream ids(list);
            if (list != "all") for (std::string id; std::getline(ids, id, ',');) tracks->channels.push_back(number(id));
            if (list != "all" && tracks->channels.empty()) throw Error(ErrorCode::invalid, "Expected all or track and group IDs");
        } else if (option == "--versions" && !versions && args.size() - index >= 2) {
            versions = args[++index];
        } else if (option == "--only-tracks" && config.tracks.empty() && args.size() - index >= 2) {
            config.tracks = track_ids(args[++index], listening_table_max_rows);
        } else if (option == "--effects" && !set_effects && tracks && args.size() - index >= 2) {
            const auto& effects = args[++index];
            if (effects != "before" && effects != "after" && effects != "both")
                throw Error(ErrorCode::invalid, "--effects must be before, after or both");
            tracks->before = effects != "after";
            tracks->after = effects != "before";
            set_effects = true;
        }
        else if (option == "--stereo" && !stereo_flag) stereo_flag = true;
        else if (option == "--mono" && !mono_flag) mono_flag = true;
        else if (option == "--lufs" && !set_lufs && args.size() - index >= 2) {
            options.target_lufs = real_number(args[++index]);
            set_lufs = true;
        } else if (option == "--peak" && !set_peak && args.size() - index >= 2) {
            options.target_peak = real_number(args[++index]);
            set_peak = true;
        } else if (option == "--true-peak" && !set_true_peak && args.size() - index >= 2) {
            options.true_peak_ceiling = real_number(args[++index]);
            set_true_peak = true;
        } else if (option == "--loop" && !loop_flag) loop_flag = true;
        else if (option == "--overwrite" && !replace && !keep_both) replace = true;
        else if (option == "--keep-both" && !replace && !keep_both) keep_both = true;
        else if (option == "--report" && !report) report = true;
        else if (option == "--loudness" && !options.measure) options.measure = true;
        else if (option == "--dither" && !options.dither) options.dither = true;
        else if (option == "--solo" && !options.solo) options.solo = true;
        else if (option == "--file-format" && !set_file_format && args.size() - index >= 2) {
            options.format = parse_audio_file_format(args[++index]);
            set_file_format = true;
        } else if (option == "--format" && !set_format && args.size() - index >= 2) {
            options.samples = parse_wave_samples(args[++index]);
            set_format = true;
        } else if (option == "--quality" && !set_quality && args.size() - index >= 2) {
            const auto& value = args[++index];
            int parsed_quality{};
            const auto* end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, parsed_quality);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                throw Error(ErrorCode::invalid, "OGG Vorbis quality must be a whole number from 0 to 10");
            options.quality = parsed_quality;
            set_quality = true;
        } else if (option == "--bitrate" && !set_bitrate && args.size() - index >= 2) {
            const auto& value = args[++index];
            unsigned parsed_bitrate{};
            const auto* end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, parsed_bitrate);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                throw Error(ErrorCode::invalid, "MP3 bitrate must be 128, 192, 256 or 320 kbps");
            options.bitrate_kbps = parsed_bitrate;
            set_bitrate = true;
        } else if (option == "--tail" && !set_tail && args.size() - index >= 2) {
            options.tail = parse_wave_tail(args[++index]);
            set_tail = true;
        } else if (option == "--silence-db" && !set_silence && args.size() - index >= 2) {
            const auto& value = args[++index];
            const auto* end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, options.silence_db);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                throw Error(ErrorCode::invalid, "The silence threshold must be a whole number of dBFS");
            set_silence = true;
        }
        else if (option == "--range" && !config.range && args.size() - index >= 3) {
            config.range = TickRange{tick(args[index + 1]), tick(args[index + 2])};
            index += 2;
        } else if (option == "--section" && !section && args.size() - index >= 2) {
            section = args[++index];
        } else if (option == "--rate" && !set_rate && args.size() - index >= 2) {
            config.sample_rate = sample_rate(args[++index]);
            set_rate = true;
        } else {
            throw Error(ErrorCode::invalid, "Unknown, duplicate or incomplete render option: " + option);
        }
    }
    if (section && config.range) throw Error(ErrorCode::invalid, "Choose --range or --section, not both");
    if (stereo_flag && mono_flag) throw Error(ErrorCode::invalid, "Choose --stereo or --mono, not both");
    if (loop_flag && !config.range && !section) throw Error(ErrorCode::invalid, "--loop requires --range or --section");
    options.mono = mono_flag;
    options.loop = loop_flag;
    config.production_stereo = stereo_flag || mono_flag;
    if (set_silence && options.tail != WaveTail::trim)
        throw Error(ErrorCode::invalid, "--silence-db requires --tail trim");
    if (set_format && options.format == AudioFileFormat::ogg)
        throw Error(ErrorCode::invalid, "OGG Vorbis ignores --format; use --quality 0 to 10");
    if (set_format && options.format == AudioFileFormat::mp3)
        throw Error(ErrorCode::invalid, "MP3 ignores --format; use --bitrate 128, 192, 256 or 320");
    if (options.measure && !report) throw Error(ErrorCode::invalid, "--loudness requires --report");
    validate_wave_options(options, config.production_stereo, config.sample_rate);
    if (!config.tracks.empty() && tracks) throw Error(ErrorCode::invalid, "Choose --tracks or --only-tracks, not both");
    if (!config.tracks.empty() && options.solo) throw Error(ErrorCode::invalid, "Choose --solo or --only-tracks, not both");
    if (tracks && mono_flag) throw Error(ErrorCode::invalid, "--mono applies to one mix, not separate tracks");
    if (tracks && loop_flag) throw Error(ErrorCode::invalid, "--loop applies to one mix, not separate tracks");
    if (tracks && (has_wave_level_target(options) || options.true_peak_ceiling))
        throw Error(ErrorCode::invalid, "Level targets apply to one mix, not separate tracks");
    if (tracks && !config.production_stereo) throw Error(ErrorCode::invalid, "--tracks requires --stereo");
    if (tracks && replace) throw Error(ErrorCode::invalid, "--tracks writes a new folder. Use --keep-both instead of --overwrite");
    if (tracks && options.measure) throw Error(ErrorCode::invalid, "--loudness measures one file, not separate tracks");
    if (versions && (tracks || !config.tracks.empty())) throw Error(ErrorCode::invalid, "--versions writes whole mixes, not tracks");
    if (versions && mono_flag) throw Error(ErrorCode::invalid, "--mono applies to one mix, not versions");
    if (versions && loop_flag) throw Error(ErrorCode::invalid, "--loop applies to one mix, not versions");
    if (versions && (has_wave_level_target(options) || options.true_peak_ceiling))
        throw Error(ErrorCode::invalid, "Level targets apply to one mix, not versions");
    if (versions && !config.production_stereo) throw Error(ErrorCode::invalid, "--versions requires --stereo");
    if (versions && replace) throw Error(ErrorCode::invalid, "--versions writes a new folder. Use --keep-both instead of --overwrite");
    const auto input = path(args[1]);
    const auto project = load_project(input);
    if (section) config.range = section_range(project, *section);
    auto output = std::filesystem::absolute(path(args[2]));
    const auto warnings = external_midi_warnings(project, options.solo, config.tracks,
        tracks ? std::span<const std::uint64_t>(tracks->channels) : std::span<const std::uint64_t>{});
    for (const auto& warning : warnings)
        std::cerr << "Track " << warning.channel << ": external MIDI is missing from this render (" << warning.reason << ")\n";
    if (tracks) {
        tracks->wave = options;
        if (keep_both) output = available_folder(output.parent_path(), utf8(output.filename()));
        ExportControl control;
        const auto watch = watch_interrupt([&control] { control.cancel(); });
        const auto result = export_tracks(project, config, devices, output, control, *tracks);
        if (report) write_track_report(result, warnings);
        return;
    }
    if (versions) {
        if (keep_both) output = available_folder(output.parent_path(), utf8(output.filename()));
        std::vector<VariantId> chosen;
        if (*versions == "all") {
            for (const auto& version : song_versions(project)) if (!version.away) chosen.push_back(version.variant);
        } else if (*versions != "suggested") {
            std::istringstream ids(*versions);
            for (std::string id; std::getline(ids, id, ',');) chosen.push_back({number(id)});
            if (chosen.empty()) throw Error(ErrorCode::invalid, "Expected suggested, all or variant IDs, where 0 is Original");
        }
        ExportControl control;
        const auto watch = watch_interrupt([&control] { control.cancel(); });
        const auto result = export_versions(versions_to_export(project, chosen, devices), config, devices, output, utf8(input.stem()), control, options);
        if (report) write_version_report(result, warnings);
        return;
    }
    if (keep_both) {
        if (!output.has_extension()) throw Error(ErrorCode::invalid, "--keep-both requires a file name with an extension");
        output = available_output(output.parent_path(), utf8(output.filename()));
    }
    const auto destination = select_wave_destination(output, input);
    if (destination.exists() && !replace)
        throw Error(ErrorCode::conflict, "Output exists. Use --overwrite, --keep-both or choose a different name.");
    ExportControl control;
    const auto watch = watch_interrupt([&control] { control.cancel(); });
    const auto result = export_wave(project, config, devices, destination, replace, control, {}, {}, options);
    if (report) {
        const auto& applied = result.options;
        const auto peak = std::max(result.left_peak, result.right_peak);
        const bool targeted = has_wave_level_target(applied) || applied.true_peak_ceiling.has_value();
        std::cout << std::setprecision(15)
                  << "{\"renderer\":\"" << (applied.mono ? "native-mono" : config.production_stereo ? "native-stereo" : "reference-sine")
                  << "\",\"rendererVersion\":1,\"sampleRate\":" << result.sample_rate
                  << ",\"channels\":" << result.channels << ",\"frames\":" << result.frames
                  << ",\"durationSeconds\":" << static_cast<double>(result.frames) / result.sample_rate
                  << ",\"startFrame\":" << result.start_frame << ",\"occurrenceFrames\":" << result.occurrence_frames
                  << ",\"soundingOccurrences\":" << result.sounding_occurrences
                  << ",\"scheduleBytes\":" << result.schedule_bytes
                  << ",\"outputBufferBytes\":" << result.output_buffer_bytes
                  << ",\"processingScratchBytes\":" << result.processing_scratch_bytes
                  << ",\"decodedAssetBytes\":" << result.decoded_asset_bytes
                  << ",\"encodedAssetBytes\":" << result.encoded_asset_bytes
                  << ",\"preClampOverRangeByChannel\":[" << result.left_over_range;
        if (result.channels == 2) std::cout << ',' << result.right_over_range;
        std::cout << ']';
        if (config.production_stereo) {
            std::cout << ",\"fileFormat\":\"" << audio_file_format_name(applied.format)
                      << "\",\"format\":\"" << wave_samples_name(applied.samples) << '"';
            if (applied.format == AudioFileFormat::ogg)
                std::cout << ",\"quality\":" << applied.quality.value_or(vorbis_quality_default);
            if (applied.format == AudioFileFormat::mp3)
                std::cout << ",\"bitrateKbps\":" << applied.bitrate_kbps.value_or(mp3_bitrate_default_kbps);
            std::cout << ",\"dither\":" << (applied.dither ? "true" : "false")
                      << ",\"tail\":\"" << wave_tail_name(applied.tail) << "\",\"solo\":" << (applied.solo ? "true" : "false") << ",\"trimmedFrames\":" << result.trimmed_frames
                      << ",\"measurementsStage\":\"" << result.measurements_stage
                      << "\",\"peakDbfs\":" << decibels(peak > 0 ? std::optional{20 * std::log10(peak)} : std::nullopt)
                      << ",\"clippedSamples\":" << result.clipped_samples()
                      << ",\"effectTailFrames\":" << result.effect_tail_frames
                      << ",\"effectTailTruncated\":" << (result.effect_tail_truncated ? "true" : "false");
        }
        if (applied.measure || targeted)
            std::cout << ",\"truePeakDbtp\":" << decibels(result.true_peak_dbtp)
                      << ",\"integratedLufs\":" << decibels(result.loudness_lufs);
        if (applied.mono) std::cout << ",\"mono\":true";
        if (targeted) {
            if (applied.target_lufs) std::cout << ",\"targetLufs\":" << *applied.target_lufs;
            if (applied.target_peak) std::cout << ",\"targetPeakDbfs\":" << *applied.target_peak;
            if (applied.true_peak_ceiling) std::cout << ",\"truePeakCeilingDbtp\":" << *applied.true_peak_ceiling;
            std::cout << ",\"gainDb\":" << result.gain_db << ",\"targetCapped\":" << (result.target_capped ? "true" : "false");
        }
        if (applied.loop) {
            std::cout << ",\"loop\":true,\"loopFrames\":" << result.loop_frames
                      << ",\"loopBoundaryStep\":" << result.loop_boundary_step
                      << ",\"loopPassDifference\":" << result.loop_pass_difference
                      << ",\"loopWarnings\":[";
            for (std::size_t index = 0; index < result.loop_warnings.size(); ++index) {
                if (index) std::cout << ',';
                std::cout << json_quote(result.loop_warnings[index]);
            }
            std::cout << ']';
        }
        write_external_warnings(warnings);
        std::cout << ",\"fileName\":" << json_quote(utf8(destination.path().filename())) << "}\n";
    }
}

// RENDER-001 (ADR-075): a channel becomes an asset of the same project, in one saved edit.
void render_to_audio(const std::vector<std::string>& args, const kj::DeviceCatalog& devices) {
    using namespace kj;
    ChannelRenderRequest request;
    RenderPlacement placement;
    bool report{}, set_rate{}, set_name{};
    std::optional<std::string> section;
    request.channel = args[2] == "master" ? 0 : number(args[2]);
    if (!request.channel && args[2] != "master")
        throw Error(ErrorCode::invalid, "Expected a track ID, a group ID or master");
    for (std::size_t index = 3; index < args.size(); ++index) {
        const auto& option = args[index];
        const auto left = args.size() - index;
        if (option == "--before-effects" && !request.before_effects) request.before_effects = true;
        else if (option == "--cut-tail" && request.tail) request.tail = false;
        else if (option == "--asset-only" && placement.place) placement.place = false;
        else if (option == "--mute-original" && !placement.mute_original) placement.mute_original = true;
        else if (option == "--report" && !report) report = true;
        else if (option == "--range" && !request.range && left >= 3) {
            request.range = TickRange{tick(args[index + 1]), tick(args[index + 2])};
            index += 2;
        } else if (option == "--section" && !section && left >= 2) section = args[++index];
        else if (option == "--items" && request.items.empty() && left >= 2) {
            std::istringstream values(args[++index]);
            for (std::string value; std::getline(values, value, ',');) request.items.push_back(number(value));
            if (request.items.empty()) throw Error(ErrorCode::invalid, "--items needs at least one ID");
        } else if (option == "--name" && !set_name && left >= 2) {
            placement.name = args[++index];
            if (placement.name.empty()) throw Error(ErrorCode::invalid, "Invalid audio asset name");
            set_name = true;
        } else if (option == "--rate" && !set_rate && left >= 2) {
            request.sample_rate = sample_rate(args[++index]);
            set_rate = true;
        } else {
            throw Error(ErrorCode::invalid, "Unknown, duplicate or incomplete render option: " + option);
        }
    }
    if (section && request.range) throw Error(ErrorCode::invalid, "Choose --range or --section, not both");
    ProjectStorage storage(path(args[1]));
    auto current = storage.open();
    if (!current.saved) throw Error(ErrorCode::missing, "The project does not exist");
    if (current.candidate) throw Error(ErrorCode::conflict, "Resolve the interrupted project save first");
    Session session(std::move(*current.saved), devices);
    const auto project = session.snapshot().project;
    if (section) request.range = section_range(*project, *section);
    placement.channel = request.channel;
    placement.before_effects = request.before_effects;
    placement = checked_placement(*project, std::move(placement));

    std::stop_source stop;
    ChannelRender audio;
    {
        const auto watch = watch_interrupt([&stop] { stop.request_stop(); });
        audio = render_channel(*project, request, devices, stop.get_token());
    }
    const auto content = AssetMedia::create(audio.sample_rate, audio.channels, audio.samples);
    // From here the project is written, so an interrupt no longer applies.
    if (export_interrupt) throw AudioCancelled();
    const auto commands = placement_commands(*project, *project, placement, audio.ticks.start, content);
    const auto edit = session.commit(0, commands);
    storage.save(*edit.state.project);
    const auto asset = edit.created_assets.front();
    if (!report) {
        std::cout << asset.value << '\n';
        return;
    }
    const auto& media = content->metadata();
    std::cout << std::setprecision(10) << "{\"assetId\":\"" << asset.value << "\",\"name\":" << json_quote(placement.name);
    if (placement.place)
        std::cout << ",\"trackId\":\"" << edit.created[0] << "\",\"regionId\":\"" << edit.created[1] << '"';
    std::cout << ",\"startTick\":" << audio.ticks.start.value << ",\"endTick\":" << audio.ticks.end.value
              << ",\"sampleRateHz\":" << media.rate << ",\"channels\":" << media.channels << ",\"frames\":" << media.frames
              << ",\"tailFrames\":" << audio.tail_frames << ",\"tailTruncated\":" << (audio.tail_truncated ? "true" : "false")
              << ",\"peakDbfs\":" << 20 * std::log10(audio.peak) << ",\"digest\":" << json_quote(media.digest)
              << ",\"bytes\":" << media.bytes << ",\"originalMuted\":" << (placement.mute_original ? "true" : "false")
              << ",\"revision\":\"" << edit.state.revision << "\"}\n";
}

unsigned milli_bpm(const std::string& value) {
    double bpm{};
    const auto* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, bpm);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !(bpm * 1000 >= kj::min_tempo && bpm * 1000 <= kj::max_tempo))
        throw kj::Error(kj::ErrorCode::invalid, "Expected a tempo in BPM");
    return static_cast<unsigned>(std::lround(bpm * 1000));
}

void write_analysis(const kj::ReferenceSignal& signal) {
    const auto stats = kj::analyze_signal(signal.audio);
    std::cout << std::setprecision(std::numeric_limits<double>::max_digits10);
    const auto db = [](std::optional<double> value) {
        if (value) std::cout << *value;
        else std::cout << "null";
    };
    std::cout << "{\"renderer\":\"reference-sine\",\"rendererVersion\":1,"
              << "\"algorithm\":\"pcm16-time-domain\",\"algorithmVersion\":1,"
              << "\"sampleRateHz\":" << signal.audio.sample_rate << ",\"channels\":1,"
              << "\"startTick\":" << signal.ticks.start.value << ",\"endTick\":" << signal.ticks.end.value
              << ",\"absoluteStartFrame\":\"" << signal.start_frame
              << "\",\"sampleCount\":\"" << stats.frames.end - stats.frames.start
              << "\",\"wholeRenderPreClampOverRangeSamples\":\"" << signal.over_range_samples
              << "\",\"postClampSaturationSamples\":\"" << stats.saturation_samples
              << "\",\"peakLinear\":" << stats.peak << ",\"rmsLinear\":" << stats.rms
              << ",\"silence\":" << (stats.peak == 0 ? "true" : "false") << ",\"peakDbfs\":";
    db(stats.peak_dbfs);
    std::cout << ",\"rmsDbfs\":";
    db(stats.rms_dbfs);
    std::cout << "}\n";
}

void write_stereo_analysis(const kj::ReferenceSignal& signal) {
    std::cout << std::setprecision(std::numeric_limits<double>::max_digits10)
              << "{\"renderer\":\"native-stereo\",\"rendererVersion\":1,"
                 "\"algorithm\":\"pcm16-time-domain\",\"algorithmVersion\":1,\"channels\":2,\"sampleRateHz\":"
              << signal.audio.sample_rate << ",\"frameCount\":\"" << signal.audio.frame_count()
              << "\",\"sampleCount\":\"" << 2 * signal.audio.frame_count()
              << "\",\"absoluteStartFrame\":\"" << signal.start_frame << "\",\"startTick\":" << signal.ticks.start.value
              << ",\"endTick\":" << signal.ticks.end.value << ",\"channelMeasurements\":[";
    for (unsigned channel = 0; channel < 2; ++channel) {
        const auto stats = kj::analyze_signal(signal.audio, {}, {}, channel);
        std::cout << (channel == 0 ? "" : ",") << "{\"channel\":" << channel
                  << ",\"label\":\"" << (channel == 0 ? "left" : "right") << "\",\"peakLinear\":"
                  << stats.peak << ",\"rmsLinear\":" << stats.rms << ",\"preClampOverRangeSamples\":\""
                  << (channel == 0 ? signal.left_over_range : signal.right_over_range)
                  << "\",\"postClampSaturationSamples\":\"" << stats.saturation_samples << "\"}";
    }
    std::cout << "]}\n";
}

std::vector<kj::TrackId> track_ids(std::string_view rest, std::size_t limit) {
    using namespace kj;
    std::vector<TrackId> chosen;
    for (;;) {
        const auto comma = rest.find(',');
        const TrackId track{number(std::string(rest.substr(0, comma)))};
        if (std::ranges::find(chosen, track) != chosen.end()) throw Error(ErrorCode::invalid, "Duplicate track");
        if (chosen.size() == limit) throw Error(ErrorCode::limit, "Too many tracks");
        chosen.push_back(track);
        if (comma == std::string_view::npos) return chosen;
        rest.remove_prefix(comma + 1);
    }
}

// Measurements hear the music, not the Solo the project was saved with (ADR-073).
kj::Project load_music(const std::string& file) { return kj::without_solo(kj::load_project(path(file))); }

// ANALYSIS-001: listening analyzers over one render, or the A/B comparison of two projects over the same range.
void listen_to(const std::vector<std::string>& args, const kj::DeviceCatalog& devices) {
    using namespace kj;
    RenderConfig config;
    std::size_t index = 2;
    if (args.size() >= 4 && !args[2].starts_with("--")) {
        config.range = TickRange{tick(args[2]), tick(args[3])};
        index = 4;
    }
    std::optional<std::string> list, compare, stems, section, table;
    std::optional<unsigned> table_bars;
    bool bars{}, events{};
    for (; index < args.size(); ++index) {
        const auto& option = args[index];
        if (option == "--stereo" && !config.production_stereo) config.production_stereo = true;
        else if (option == "--section" && !section && !config.range && index + 1 < args.size()) section = args[++index];
        else if (option == "--only-tracks" && config.tracks.empty() && index + 1 < args.size())
            config.tracks = track_ids(args[++index], listening_table_max_rows);
        else if (option == "--bars" && !bars) bars = true;
        else if (option == "--events" && !events) events = true;
        else if (option == "--analyzers" && !list && index + 1 < args.size()) list = args[++index];
        else if (option == "--compare" && !compare && !stems && index + 1 < args.size()) compare = args[++index];
        else if (option == "--stems" && !stems && !compare && index + 1 < args.size()) stems = args[++index];
        else if (option == "--table" && !table && index + 1 < args.size()) table = args[++index];
        else if (option == "--bars-per-section" && !table_bars && index + 1 < args.size())
            table_bars = static_cast<unsigned>(std::clamp<std::uint64_t>(number(args[++index]), 1, 100'000));
        else throw Error(ErrorCode::invalid, "Unknown, duplicate or incomplete analyze option: " + option);
    }
    if (table) {
        if (bars || events || compare || stems || !config.tracks.empty())
            throw Error(ErrorCode::invalid, "--table takes only --analyzers, --bars-per-section and a range");
        const auto project = load_music(args[1]);
        if (section) config.range = section_range(project, *section);
        ListeningTableRequest request{parse_listening_analyzers(list.value_or("loudness,bands")), table_bars.value_or(0), {}};
        if (*table == "mix") request.mix_only = true;
        else if (*table != "all") request.tracks = track_ids(*table, listening_table_max_rows);
        const auto measured = listen_to_tracks(project, config, devices, request);
        std::cout << std::setprecision(10) << "{\"renderer\":\"native-stereo\",\"sampleRateHz\":" << measured.sample_rate
                  << ",\"startTick\":" << measured.ticks.start.value << ",\"endTick\":" << measured.ticks.end.value
                  << ",\"frameCount\":\"" << measured.frames << "\",\"table\":";
        write_listening_table(std::cout, measured);
        std::cout << "}\n";
        return;
    }
    if (table_bars) throw Error(ErrorCode::invalid, "--bars-per-section needs --table");
    if (!config.tracks.empty() && stems) throw Error(ErrorCode::invalid, "Choose --only-tracks or --stems, not both");
    if (!list) throw Error(ErrorCode::invalid, "--bars, --events, --compare and --stems need --analyzers");
    const auto analyzers = parse_listening_analyzers(*list);
    // Production stereo streams block by block, so it is bounded by the local export limit rather than the
    // retained 120-second analysis cap. The mono reference render stays retained.
    const auto measure = [&](const Project& project, const RenderConfig& settings) {
        if (settings.production_stereo) return listen_production(project, settings, devices, analyzers, bars);
        const auto signal = render_signal(project, settings, devices);
        auto segments = bars ? listening_bars(project, signal) : std::vector<ListeningSegment>{};
        auto result = listen(signal.audio, analyzers, segments);
        return StreamedListening{signal.audio.sample_rate, signal.ticks, signal.start_frame, signal.audio.frame_count(),
                                 std::move(segments), std::move(result)};
    };
    const auto project = load_music(args[1]);
    if (section) config.range = section_range(project, *section);
    const auto mix = measure(project, config);
    std::optional<TempoIndex> mix_tempo;
    std::optional<ListeningEventTiming> mix_events;
    if (events) {
        mix_tempo.emplace(project.tempos, mix.sample_rate);
        mix_events.emplace(ListeningEventTiming{&*mix_tempo, mix.start_frame});
    }
    std::cout << std::setprecision(10) << "{\"renderer\":\""
              << (config.production_stereo ? "native-stereo" : "reference-sine")
              << "\",\"rendererVersion\":1,\"sampleRateHz\":" << mix.sample_rate
              << ",\"channels\":" << (config.production_stereo ? 2 : 1) << ",\"startTick\":" << mix.ticks.start.value
              << ",\"endTick\":" << mix.ticks.end.value << ",\"absoluteStartFrame\":\"" << mix.start_frame
              << "\",\"frameCount\":\"" << mix.frames << "\",";
    if (stems) {
        // Each stem is the same range rendered as a canonical candidate with only that track soloed.
        const auto chosen = track_ids(*stems, listening_max_stems);
        auto stem_config = config;
        stem_config.range = mix.ticks;
        std::vector<ListeningStem> measured;
        for (const auto track : chosen) {
            const auto found = std::ranges::find(project.tracks, track, &Track::id);
            if (found == project.tracks.end()) throw Error(ErrorCode::missing, "Unknown stem track");
            std::vector<Command> solo;
            for (const auto& each : project.tracks)
                if (each.mix.solo != (each.id == track)) solo.push_back(SetTrackSolo{each.id, each.id == track});
            Session session(project, devices);
            const auto candidate = solo.empty() ? session.snapshot().project
                                                : session.preview(session.snapshot().revision, solo).state.project;
            measured.push_back({track.value, found->name, measure(*candidate, stem_config).result});
        }
        std::cout << "\"stems\":";
        write_listening_stems(std::cout, mix.result, measured, mix.segments, mix_events ? &*mix_events : nullptr);
    } else if (compare) {
        const auto other_project = load_music(*compare);
        // A named section is compared with the section of the same name, which may sit elsewhere.
        auto other_config = config;
        if (section) other_config.range = section_range(other_project, *section);
        const auto other = measure(other_project, other_config);
        if (other.frames != mix.frames)
            throw Error(ErrorCode::invalid, "Compared renders must have the same length; pass the same tick range");
        std::optional<TempoIndex> other_tempo;
        std::optional<ListeningEventTiming> other_events;
        if (events) {
            other_tempo.emplace(other_project.tempos, other.sample_rate);
            other_events.emplace(ListeningEventTiming{&*other_tempo, other.start_frame});
        }
        std::cout << "\"comparison\":";
        write_listening_comparison(std::cout, mix.result, mix.segments, other.result, other.segments,
                                   mix_events ? &*mix_events : nullptr, other_events ? &*other_events : nullptr);
    } else {
        std::cout << "\"listening\":";
        write_listening(std::cout, mix.result, mix.segments, mix_events ? &*mix_events : nullptr);
    }
    std::cout << "}\n";
}

void save_output_project(const std::filesystem::path& destination, const kj::Project& project, bool overwrite) {
    kj::save_project(destination, project,
        overwrite ? kj::ProjectSaveMode::replace_existing : kj::ProjectSaveMode::refuse_existing);
}

// SCRIPT-001: runs a Lua program on a project. The result goes to a new file, or nowhere for a preview.
int run_script(const std::vector<std::string>& args, const kj::DeviceCatalog& devices) {
    using namespace kj;
    script::Request request;
    const bool preview = args[3] == "--preview";
    bool report = preview;
    bool overwrite = false;
    for (std::size_t i = 4; i < args.size(); ++i) {
        if (args[i] == "--report") report = true;
        else if (args[i] == "--overwrite" && !overwrite) overwrite = true;
        else if (args[i] == "--args" && i + 1 < args.size()) request.args = read_json(args[++i]);
        else if (args[i] == "--seed" && i + 1 < args.size()) request.seed = static_cast<std::int64_t>(std::min(number(args[++i]), std::uint64_t{INT64_MAX}));
        else if (args[i] == "--save" && i + 1 < args.size()) request.save = args[++i];
        else throw Error(ErrorCode::format, "Usage: script PROJECT SCRIPT.lua|saved:NAME OUTPUT|--preview [--args JSON] [--seed N] [--save NAME] [--report] [--overwrite]");
    }
    if (preview && overwrite)
        throw Error(ErrorCode::invalid, "--overwrite requires an output project; --preview writes no file");
    if (!script::isolation_available()) throw Error(ErrorCode::version, "Scripts cannot run on this system yet, because their isolation is not available");
    constexpr std::string_view saved = "saved:";
    const auto source = path(args[1]);
    const auto refuse_output = [&](const std::filesystem::path& input) {
        if (!preview && same_file(input, path(args[3]))) throw Error(ErrorCode::invalid, "A script requires a separate output file");
    };
    refuse_output(source);
    if (args[2].starts_with(saved)) {
        request.saved = args[2].substr(saved.size());
        if (request.saved.empty()) throw Error(ErrorCode::format, "Name a script of the project after saved:");
    } else {
        const auto program = path(args[2]);
        refuse_output(program);
        std::ifstream file(program, std::ios::binary);
        if (!file) throw Error(ErrorCode::io, "Cannot open the script");
        request.source.resize(script::max_source_bytes + 1); // One more, so a longer file is refused and not cut.
        file.read(request.source.data(), static_cast<std::streamsize>(request.source.size()));
        request.source.resize(static_cast<std::size_t>(file.gcount()));
    }

    Session session(load_project(source), devices, application_media_services());
    const auto base = session.snapshot();
    std::stop_source stop;
    const auto watcher = watch_interrupt([&] { stop.request_stop(); });
    const auto result = script::run_on_project(program_beside("kj-script"), base, devices, application_media_services(), request, {}, stop.get_token());
    const auto& failure = result.outcome.failure;
    if (!failure && !preview) {
        if (!result.commands.empty()) (void)session.commit(base.revision, result.commands, {script::max_created, script::max_commands});
        save_output_project(path(args[3]), *session.snapshot().project, overwrite);
    }
    if (report) {
        script::write_report(std::cout, result, base.revision);
        std::cout << '\n';
    } else {
        std::cout << result.outcome.printed;
        if (!failure) {
            write_client_json(std::cout, result.outcome.result);
            std::cout << '\n';
        }
    }
    if (!failure) return 0;
    std::cerr << failure->code << ": ";
    if (!failure->operation.empty()) std::cerr << failure->operation << ": ";
    std::cerr << failure->message;
    if (failure->line) std::cerr << ", line " << failure->line;
    std::cerr << '\n';
    return failure->code == "script_cancelled" ? 130 : 1;
}

// ADR-115. Each call reads what changed in the folders first, because no desktop runs beside it.
void library_command(const std::vector<std::string>& args) {
    using namespace kj;
    auto& library = application_sample_library();
    const auto& op = args[0];
    const auto size = args.size();
    if (op == "library-add-folder" && size == 2) library.add_folder(path(args[1]));
    else if (op == "library-change-folder" && size == 3) library.change_folder(path(args[1]), path(args[2]));
    else if (op == "library-remove-folder" && size == 2) library.remove_folder(path(args[1]));
    else if (!(op == "library-folders" && size == 1) && !(op == "library-list" && size <= 3) && !(op == "library-add" && (size == 3 || size == 4)) &&
             !(op == "library-remove" && size == 2) && !(op == "library-analyze" && size <= 2) && !(op == "library-set-tag" && (size == 3 || size == 4)))
        throw Error(ErrorCode::invalid, "Unknown library command or wrong arguments. Run kj-headless for the usage");
    library.scan();
    if (op == "library-list") {
        write_library_page(std::cout, library, {size > 1 ? args[1] : std::string{}, size > 2 ? args[2] : std::string{}}, 0, max_library_files);
    } else if (op == "library-add") {
        const auto project = load_project(path(args[1]));
        const auto asset = std::ranges::find(project.assets, AudioAssetId{number(args[2])}, &AudioAsset::id);
        if (asset == project.assets.end() || !asset->content) throw Error(ErrorCode::missing, "The project has no such audio asset, or its audio is unavailable");
        const auto kept = library.add(*asset->content, size == 4 ? args[3] : asset->name);
        std::cout << "{\"added\":" << (kept.added ? "true" : "false") << ",\"sound\":";
        write_library_sound(std::cout, kept.sound);
        std::cout << '}';
    } else if (op == "library-analyze") {
        if (size == 2) library.forget_analysis(args[1]);
        library.analyze();
        if (size == 2) write_library_sound(std::cout, library.find(args[1]));
        else write_library_page(std::cout, library, {}, 0, 0);
    } else if (op == "library-set-tag") {
        write_library_sound(std::cout, library.set_tag(args[1], args[2], size == 4 ? args[3] : std::string{}));
    } else if (op == "library-remove") {
        write_library_sound(std::cout, library.remove(args[1]));
    } else {
        write_library_folders(std::cout, library, true);
    }
    std::cout << '\n';
}

int run(const std::vector<std::string>& args) {
    using namespace kj;
    auto devices = make_application_devices();
    const auto size = args.size();
    if (size == 0 || (size == 1 && args[0] == "--help")) {
        std::cout << usage;
        return 0;
    }
    const auto& op = args[0];
    const auto presets = std::make_shared<PresetLibrary>(default_preset_folder());
    devices.use_presets(presets);
    if (size == 1 && op == "--version") {
        std::cout << "kj-headless " KJ_VERSION "\n";
    } else if (size == 1 && (op == "discover" || op == "discover-production" ||
               op == "discover-devices" || op == "discover-assets" || op == "discover-patterns" || op == "discover-routing")) {
        write_discovery(std::cout, devices, op == "discover-devices" ? Discovery::devices :
            op == "discover-production" ? Discovery::production :
            op == "discover-routing" ? Discovery::routing :
            op == "discover-patterns" ? Discovery::patterns :
            op == "discover-assets" ? Discovery::assets : Discovery::timing);
    } else if (op == "new" && (size == 3 || (size == 4 && args[3] == "--overwrite"))) {
        save_output_project(path(args[1]), Project{args[2], 120'000, 1, {}}, size == 4);
    } else if (size == 2 && op == "inspect") {
        write_project(std::cout, load_project(path(args[1])));
    } else if (size == 2 && op == "validate") {
        load_project(path(args[1]));
        std::cout << "valid\n";
    } else if (op == "query" && size >= 3) {
        ValueMap fields;
        for (const auto& field : std::span(args).subspan(3)) {
            const auto equals = field.find('=');
            if (equals == std::string::npos) throw Error(ErrorCode::format, "Query fields are NAME=VALUE");
            const auto text = field.substr(equals + 1);
            std::int64_t whole{};
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), whole);
            const bool number = parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
            fields.emplace_back(field.substr(0, equals), number ? Value{whole} : Value{text});
        }
        write_client_json(std::cout, read_project(args[2], load_project(path(args[1])), devices, fields));
        std::cout << '\n';
    } else if (op == "list-assets" && (size == 2 || size == 4)) {
        const auto limit = size == 4 ? number(args[3]) : 100;
        if (limit > 100) throw Error(ErrorCode::limit, "Asset page limit is 100");
        const auto project = std::make_shared<const Project>(load_project(path(args[1])));
        write_asset_page(std::cout, {0, project}, {size == 4 ? number(args[2]) : 0},
                         static_cast<std::size_t>(limit));
        std::cout << '\n';
    } else if (size == 2 && op == "item-levels") {
        write_project_item_levels(std::cout, load_project(path(args[1])));
        std::cout << '\n';
    } else if (op == "analyze-asset" && size >= 3 && size <= 11) {
        const auto analyze_usage = "Usage: analyze-asset PROJECT ASSET_ID [START_FRAME END_FRAME] [--summary [OFFSET LIMIT]] [--cuts [OFFSET LIMIT]]";
        std::size_t at = 3;
        std::optional<FrameRange> given_range;
        if (at < args.size() && args[at] != "--summary" && args[at] != "--cuts") {
            if (at + 1 >= args.size()) throw Error(ErrorCode::format, analyze_usage);
            given_range = FrameRange{number(args[at]), number(args[at + 1])};
            at += 2;
        }
        std::optional<SamplePage> phrases, cuts;
        while (at < args.size()) {
            const auto flag = args[at++];
            const bool is_summary = flag == "--summary", is_cuts = flag == "--cuts";
            if ((!is_summary && !is_cuts) || (is_summary && phrases) || (is_cuts && cuts))
                throw Error(ErrorCode::format, analyze_usage);
            const auto max_page = is_summary ? sample_phrase_page : sample_cut_page;
            SamplePage page{0, max_page};
            if (at < args.size() && args[at] != "--summary" && args[at] != "--cuts") {
                if (at + 1 >= args.size() || args[at + 1] == "--summary" || args[at + 1] == "--cuts")
                    throw Error(ErrorCode::format, analyze_usage);
                page = {number(args[at]), number(args[at + 1])};
                at += 2;
            }
            if (page.limit == 0 || page.limit > max_page)
                throw Error(ErrorCode::limit, "Pages contain between 1 and " + std::to_string(max_page) +
                                                  (is_summary ? " phrases" : " cuts"));
            (is_summary ? phrases : cuts) = page;
        }
        const auto project = load_project(path(args[1]));
        const auto content = available_asset(project, {number(args[2])});
        const auto& media = content->metadata();
        const auto range = given_range.value_or(FrameRange{0, media.frames});
        std::cout << std::setprecision(10);
        write_sample_analysis(std::cout, analyze_sample({content->samples(), media.rate, media.channels, range},
                                                        sample_context(*find_asset(project, {number(args[2])}))),
                              phrases, cuts);
        std::cout << '\n';
    } else if (op == "fit" && size >= 3 && size % 2 == 1 && size <= 7) {
        FitRequest request{{number(args[2])}};
        for (std::size_t i = 3; i < args.size(); i += 2) {
            if (args[i] == "--base") {
                std::istringstream list(args[i + 1]);
                for (std::string id; std::getline(list, id, ',');) request.base.push_back({number(id)});
            } else if (args[i] == "--bpm") {
                request.milli_bpm = milli_bpm(args[i + 1]);
            } else throw Error(ErrorCode::format, "Unknown fit option");
        }
        const auto project = load_project(path(args[1]));
        std::cout << std::setprecision(10);
        write_fit(std::cout, project, fit_item(project, request, devices));
        std::cout << '\n';
    } else if (op == "fit-candidates" && size >= 4 && size % 2 == 0 && size <= 8) {
        FitCandidatesRequest request{{static_cast<std::int64_t>(number(args[2]))}, {}};
        {
            std::istringstream assets_list(args[3]);
            for (std::string id; std::getline(assets_list, id, ',');) request.assets.push_back({number(id)});
        }
        for (std::size_t i = 4; i < args.size(); i += 2) {
            if (args[i] == "--base") {
                std::istringstream track_list(args[i + 1]);
                for (std::string id; std::getline(track_list, id, ',');) request.base.push_back({number(id)});
            } else if (args[i] == "--bpm") {
                request.milli_bpm = milli_bpm(args[i + 1]);
            } else throw Error(ErrorCode::format, "Unknown fit-candidates option");
        }
        const auto project = load_project(path(args[1]));
        std::cout << std::setprecision(10);
        write_fit_candidates(std::cout, project, fit_candidates(project, request, devices));
        std::cout << '\n';
    } else if ((size == 5 && op == "device-query") || (size == 6 && op == "insert-query")) {
        const bool insert = op == "insert-query";
        write_device_query(std::cout, load_project(path(args[1])), devices, number(args[2]), insert ? number(args[3]) : 0,
                           args[insert ? 4 : 3], args[insert ? 5 : 4]);
        std::cout << '\n';
    } else if (op == "device-values" && (size == 4 || size == 5)) {
        write_device_values(std::cout, find_device(load_project(path(args[1])), devices, number(args[2]), number(args[3])), {}, 0,
                            device_page_limit, size == 5 ? args[4] : std::string{});
        std::cout << '\n';
    } else if (op == "device-value-for-text" && size == 6) {
        const auto device = find_device(load_project(path(args[1])), devices, number(args[2]), number(args[3]));
        write_device_match(std::cout, device, device_parameter_index(*device.provider, args[4]), args[5]);
        std::cout << '\n';
    } else if (op == "list-presets" && size <= 2) {
        write_preset_page(std::cout, presets->list(), devices, size == 2 ? args[1] : std::string{}, 0, max_presets, true);
        std::cout << '\n';
    } else if (op == "save-preset" && size == 5) {
        const auto slot = number(args[3]);
        const auto project = load_project(path(args[1]));
        const auto device = find_device(project, devices, number(args[2]), slot);
        write_preset(std::cout, save_device_preset(*presets, application_sample_library(), args[4], slot != 0, project, device.effective,
                                                   device.provider->fingerprint), devices, true);
        std::cout << '\n';
    } else if (op == "rename-preset" && size == 3) {
        write_preset(std::cout, presets->rename(args[1], args[2]), devices, true);
        std::cout << '\n';
    } else if (op == "remove-preset" && size == 2) {
        presets->remove(args[1]);
        std::cout << "removed\n";
    } else if (op.starts_with("library-")) {
        library_command(args);
    } else if (op == "import-audio" && (size == 4 || (size == 5 && args[4] == "--report"))) {
        ProjectStorage project(path(args[1]));
        auto current = project.open();
        if (!current.saved) throw Error(ErrorCode::missing, "Create the destination project before importing");
        if (current.candidate) throw Error(ErrorCode::conflict, "Resolve the interrupted project save first");
        auto staged = StagedAudioImport::inspect(path(args[2]), false, false);
        const auto content = staged.admit().content;
        const Command command = AdmitAudioAsset{args[3], content};
        Session session(std::move(*current.saved), devices);
        const auto edit = session.commit(0, std::span{&command, 1u});
        project.save(*edit.state.project);
        const auto id = edit.created_assets.front();
        if (size == 5) {
            const auto& media = content->metadata();
            std::cout << "{\"assetId\":\"" << id.value << "\",\"name\":" << std::quoted(args[3])
                      << ",\"sampleRateHz\":" << media.rate << ",\"channels\":" << media.channels
                      << ",\"frames\":" << media.frames << ",\"digest\":" << std::quoted(media.digest)
                      << ",\"bytes\":" << media.bytes << ",\"mediaType\":" << std::quoted(media.media_type)
                      << ",\"revision\":\"" << edit.state.revision << "\",\"changed\":true,\"createdAssets\":[\""
                      << id.value << "\"]}\n";
        } else {
            std::cout << id.value << '\n';
        }
    } else if (size == 4 && op == "restore-audio") {
        ProjectStorage project(path(args[1]));
        project.restore_asset({number(args[2])}, AssetMedia::import(path(args[3])));
    } else if (op == "import-midi" && size >= 4 && size <= 6) {
        bool print_report = false, overwrite = false;
        for (std::size_t i = 4; i < size; ++i) {
            if (args[i] == "--report" && !print_report) print_report = true;
            else if (args[i] == "--overwrite" && !overwrite) overwrite = true;
            else throw Error(ErrorCode::format, "Usage: import-midi PROJECT MIDI OUTPUT [--report] [--overwrite]");
        }
        const auto project_path = path(args[1]);
        const auto midi_path = path(args[2]);
        const auto output_path = path(args[3]);
        if (same_file(project_path, output_path) || same_file(midi_path, output_path))
            throw Error(ErrorCode::invalid, "Import MIDI requires a separate output file");
        std::ifstream midi_file(midi_path, std::ios::binary);
        if (!midi_file) throw Error(ErrorCode::io, "Cannot open MIDI file");
        std::vector<std::uint8_t> midi_bytes;
        std::array<char, 16384> buffer{};
        while (midi_file.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || midi_file.gcount() > 0) {
            const auto got = static_cast<std::size_t>(midi_file.gcount());
            if (midi_bytes.size() + got > midi_max_file_bytes)
                throw Error(ErrorCode::limit,
                            "MIDI file size exceeds limit of " + std::to_string(midi_max_file_bytes) + " bytes");
            midi_bytes.insert(midi_bytes.end(), reinterpret_cast<const std::uint8_t*>(buffer.data()),
                              reinterpret_cast<const std::uint8_t*>(buffer.data() + got));
        }
        if (midi_file.bad()) throw Error(ErrorCode::io, "Failed reading MIDI file");
        Session session(load_project(project_path), devices, application_media_services());
        const auto report = import_midi_file(session, midi_bytes);
        save_output_project(output_path, *session.snapshot().project, overwrite);
        if (print_report) {
            write_midi_import_report(std::cout, report);
            std::cout << '\n';
        }
    } else if (size == 3 && op == "export-midi") {
        const auto project_path = path(args[1]);
        const auto midi_path = path(args[2]);
        if (same_file(project_path, midi_path))
            throw Error(ErrorCode::invalid, "Export MIDI requires a separate output file");
        if (std::filesystem::exists(midi_path))
            throw Error(ErrorCode::conflict, "Output MIDI file already exists");
        const auto bytes = write_midi_file(load_project(project_path));
        std::ofstream out(midi_path, std::ios::binary);
        if (!out) throw Error(ErrorCode::io, "Cannot open output MIDI file");
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) {
            out.close();
            std::error_code ignored;
            std::filesystem::remove(midi_path, ignored);
            throw Error(ErrorCode::io, "Failed writing output MIDI file");
        }
    } else if (op == "recover" && (size == 3 || size == 4)) {
        const auto& choice = args[2];
        if (size == 3 && choice == "status") {
            auto result = ProjectStorage(path(args[1])).open();
            std::cout << "saved=" << (result.saved ? "yes" : "no")
                      << " candidate=" << (result.candidate ? "yes" : "no")
                      << " interrupted=" << (result.interrupted ? "yes" : "no") << '\n';
        } else if (size == 3 && choice == "publish") {
            (void)ProjectStorage(path(args[1])).publish_candidate();
        } else if (size == 3 && choice == "keep-saved") {
            (void)ProjectStorage(path(args[1])).keep_saved();
        } else if (size == 4 && choice == "copy") {
            ProjectStorage(path(args[1])).copy_candidate(path(args[3]));
        } else {
            throw Error(ErrorCode::invalid, "Invalid project recovery choice");
        }
    } else if (size == 1 && op == "list-autosaves") {
        for (const auto& copy : list_autosaves(default_autosave_folder()))
            std::cout << copy.id << ' ' << copy.created << ' ' << std::quoted(copy.source.name) << ' '
                      << std::quoted(utf8(copy.source.project)) << (copy.project_changed ? " changed" : "") << '\n';
    } else if (size == 3 && op == "recover-autosave") {
        copy_autosave(default_autosave_folder(), args[1], path(args[2]));
    } else if (size == 2 && op == "discard-autosave") {
        AutosaveSession::open(default_autosave_folder(), args[1]).discard();
    } else if (size == 2 && op == "versions") {
        const auto history = ProjectStorage(path(args[1])).versions();
        for (const auto& variant : history.variants)
            std::cout << "variant " << std::quoted(variant.name) << ' ' << (variant.head.empty() ? "-" : variant.head)
                      << (variant.name == history.current ? " current" : "") << '\n';
        for (const auto& checkpoint : history.checkpoints) {
            if (history.thinned.contains(checkpoint.id)) continue;
            if (checkpoint.moment == Moment::none) std::cout << "checkpoint ";
            else std::cout << "moment " << moment_name(checkpoint.moment) << ' ';
            std::cout << checkpoint.id << ' ' << checkpoint.created << ' ' << std::quoted(checkpoint.name)
                      << ' ' << std::quoted(checkpoint.author);
            for (const auto& parent : checkpoint.parents) std::cout << ' ' << parent;
            std::cout << '\n';
        }
    } else if (size == 3 && op == "checkpoint") {
        ProjectStorage storage(path(args[1]));
        auto current = storage.open();
        if (!current.saved) throw Error(ErrorCode::missing, "Save the project before adding a checkpoint");
        if (current.candidate) throw Error(ErrorCode::conflict, "Resolve the interrupted project save first");
        std::cout << storage.checkpoint(*current.saved, args[2], "kj-headless").id << '\n';
    } else if (size == 3 && op == "restore-version") {
        // The saved state is kept as a checkpoint before the chosen version replaces it.
        ProjectStorage storage(path(args[1]));
        auto current = storage.open();
        if (!current.saved) throw Error(ErrorCode::missing, "Save the project before restoring a version");
        if (current.candidate) throw Error(ErrorCode::conflict, "Resolve the interrupted project save first");
        auto version = storage.open_version(args[2]);
        storage.keep_moment(*current.saved, Moment::change_music, "Before restoring a version", "kj-headless");
        storage.save(version);
    } else if (size == 4 && op == "open-version") {
        auto version = ProjectStorage(path(args[1])).open_version(args[2]);
        if (same_file(path(args[1]), path(args[3]))) throw Error(ErrorCode::invalid, "Choose a separate output file");
        ProjectStorage destination(path(args[3]));
        if (destination.open().saved) throw Error(ErrorCode::conflict, "Opening a version requires a new output file");
        destination.save(version);
    } else if (op == "variant" && size >= 4 && size <= 5) {
        ProjectStorage storage(path(args[1]));
        const auto& action = args[2];
        if (action == "create") storage.create_variant(args[3], size == 5 ? args[4] : std::string{});
        else if (action == "select" && size == 4) storage.select_variant(args[3]);
        else if (action == "rename" && size == 5) storage.rename_variant(args[3], args[4]);
        else if (action == "remove" && size == 4) storage.remove_variant(args[3]);
        else throw Error(ErrorCode::invalid, "Invalid variant action");
    } else if (size == 3 && op == "migrate") {
        auto project = load_project(path(args[1]));
        ProjectStorage destination(path(args[2]));
        if (destination.open().saved)
            throw Error(ErrorCode::conflict, "Migration requires a new output file");
        destination.save(project);
    } else if ((op == "preview" && (size == 3 || (size >= 4 && args[3] == "--report" && (size == 4 || (size == 5 && args[4] == "--short"))))) ||
               (op == "apply" && size >= 4 && size <= 6)) {
        bool short_receipt = false, overwrite = false;
        if (op == "apply") {
            for (std::size_t i = 4; i < size; ++i) {
                if (args[i] == "--short" && !short_receipt) short_receipt = true;
                else if (args[i] == "--overwrite" && !overwrite) overwrite = true;
                else throw Error(ErrorCode::format, "Usage: apply PROJECT BATCH OUTPUT [--short] [--overwrite]");
            }
        } else {
            short_receipt = size == 5;
        }
        const auto write_receipt = short_receipt ? write_short_receipt : write_edit_receipt;
        Session session(load_project(path(args[1])), devices, application_media_services());
        std::ifstream batch(path(args[2]), std::ios::binary);
        if (!batch) throw Error(ErrorCode::io, "Cannot open edit batch");
        const auto revision = session.snapshot().revision;
        const std::string text(std::istreambuf_iterator<char>(batch), {});
        NamedBatch named;
        const bool uses_names = batch_uses_names(text);
        if (uses_names) {
            named = read_named_batch(text, [&](std::span<const Command> part) { return session.preview(revision, part); });
        } else {
            std::istringstream records(text);
            named.commands = read_batch(records);
        }
        const auto& commands = named.commands;
        const auto* names = uses_names ? &named.names : nullptr;
        const auto located = [&](auto&& edit) {
            try { return edit(); }
            catch (const Error& error) { throw locate_error(error, commands); }
        };
        if (op == "preview") {
            const auto result = located([&] { return session.preview(revision, commands); });
            if (size >= 4) {
                write_receipt(std::cout, revision, result, true, names);
                std::cout << '\n';
            } else {
                write_project(std::cout, *result.state.project);
            }
        } else {
            const auto output = path(args[3]);
            if (same_file(path(args[1]), output) || same_file(path(args[2]), output)) {
                throw Error(ErrorCode::invalid, "Apply requires a separate output file");
            }
            const auto result = located([&] { return session.commit(revision, commands); });
            save_output_project(output, *result.state.project, overwrite);
            write_receipt(std::cout, revision, result, false, names);
            std::cout << '\n';
        }
    } else if (op == "batch") {
        return batch_command(args, devices);
    } else if (op == "script" && size >= 4) {
        return run_script(args, devices);
    } else if (op == "discover-script" && size == 1) {
        script::write_annotations(std::cout);
    } else if (op == "plan" && (size == 3 || (size == 4 && args[3] != "--overwrite") || (size == 5 && args[4] == "--overwrite"))) {
        // AGENT-002: the operations that reach the described project; with OUTPUT, one edit that applies them.
        std::ifstream file(path(args[2]), std::ios::binary);
        if (!file) throw Error(ErrorCode::io, "Cannot open the project description");
        std::string document(max_plan_document_bytes + 1, '\0');
        file.read(document.data(), static_cast<std::streamsize>(document.size()));
        document.resize(static_cast<std::size_t>(file.gcount()));
        const auto project = load_project(path(args[1]));
        const auto plan = plan_project(project, document, devices);
        if (size >= 4) {
            const auto output = path(args[3]);
            if (same_file(path(args[1]), output) || same_file(path(args[2]), output))
                throw Error(ErrorCode::invalid, "A plan requires a separate output file");
            Session session(project, devices, application_media_services());
            const auto commands = plan_commands(plan);
            if (!commands.empty()) (void)session.commit(session.snapshot().revision, commands);
            save_output_project(output, *session.snapshot().project, size == 5);
        }
        write_project_plan(std::cout, plan);
        std::cout << '\n';
    } else if (size == 3 && op == "diff") {
        write_project_diff(std::cout, diff_projects(load_project(path(args[1])), load_project(path(args[2]))));
        std::cout << '\n';
    } else if (op == "combine" && (size == 4 || (size == 6 && args[4] == "--take"))) {
        std::vector<std::string> take;
        if (size == 6)
            for (std::size_t start = 0; start <= args[5].size();) {
                const auto end = std::min(args[5].find(',', start), args[5].size());
                take.emplace_back(args[5].substr(start, end - start));
                start = end + 1;
            }
        write_combine_plan(std::cout, combine_projects(load_project(path(args[1])), load_project(path(args[2])),
                                                       load_project(path(args[3])), take, devices, application_media_services()));
        std::cout << '\n';
    } else if (size == 1 && op == "discover-analyzers") {
        write_listening_analyzers(std::cout);
        std::cout << '\n';
    } else if (op == "analyze" && size >= 3 &&
               (std::ranges::find(args, "--analyzers") != args.end() || std::ranges::find(args, "--table") != args.end())) {
        listen_to(args, devices);
    } else if (op == "analyze" && size >= 2) {
        RenderConfig config;
        std::optional<std::string> section;
        std::size_t index = 2;
        if (size >= 4 && !args[2].starts_with("--")) {
            config.range = TickRange{tick(args[2]), tick(args[3])};
            index = 4;
        }
        for (; index < size; ++index) {
            const auto& option = args[index];
            if (option == "--stereo" && !config.production_stereo) config.production_stereo = true;
            else if (option == "--section" && !section && !config.range && index + 1 < size) section = args[++index];
            else if (option == "--only-tracks" && config.tracks.empty() && index + 1 < size)
                config.tracks = track_ids(args[++index], listening_table_max_rows);
            else throw Error(ErrorCode::invalid, "Unknown, duplicate or incomplete analyze option: " + option);
        }
        const auto project = load_music(args[1]);
        if (section) config.range = section_range(project, *section);
        const auto signal = render_signal(project, config, devices);
        if (config.production_stereo) write_stereo_analysis(signal);
        else write_analysis(signal);
    } else if (size == 2 && op == "graph") {
        const auto project = load_project(path(args[1]));
        const auto plan = prepare_playback(project, 48'000, devices, {}, true);
        const auto mix = prepare_mix(project, plan, true);
        write_mix_graph(std::cout, build_mix_graph(project, plan, mix));
        std::cout << '\n';
    } else if (size >= 2 && op == "bench") {
        auto workers = 1u, block = static_cast<unsigned>(playback_block);
        for (std::size_t i = 2; i < args.size(); ++i) {
            const auto read = [&](unsigned& target) {
                if (i + 1 >= args.size()) throw Error(ErrorCode::invalid, "Missing benchmark value");
                try { target = static_cast<unsigned>(std::stoul(args[++i])); }
                catch (...) { throw Error(ErrorCode::invalid, "Invalid benchmark number"); }
            };
            if (args[i] == "--workers") read(workers);
            else if (args[i] == "--block") read(block);
            else throw Error(ErrorCode::invalid, "Unknown benchmark option");
        }
        if (!workers) throw Error(ErrorCode::invalid, "Benchmark workers must be positive");
        if (!block || block > playback_block) throw Error(ErrorCode::invalid, "Benchmark block must be 1 to 256 frames");
        const auto project = load_project(path(args[1]));
        RenderConfig config;
        config.production_stereo = true;
        write_mix_benchmark(std::cout, benchmark_mix(project, config, devices, false, {}, workers, block));
        std::cout << '\n';
    } else if (op == "render-to-audio" && size >= 3) {
        render_to_audio(args, devices);
    } else if (op == "render" && size >= 3) {
        render_file(args, devices);
    } else {
        std::cerr << usage;
        return 2;
    }
    if (!std::cout) throw Error(ErrorCode::io, "Output write failed");
    return 0;
}

#ifdef _WIN32
std::string utf8(const wchar_t* value) {
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, nullptr, 0, nullptr, nullptr);
    if (size == 0) throw kj::Error(kj::ErrorCode::invalid, "Invalid command line Unicode");
    std::string converted(static_cast<std::size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, converted.data(), size, nullptr, nullptr)) {
        throw kj::Error(kj::ErrorCode::invalid, "Cannot decode command line");
    }
    converted.pop_back();
    return converted;
}
#endif

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        std::vector<std::string> arguments;
        for (int index = 1; index < argc; ++index) {
#ifdef _WIN32
            arguments.push_back(utf8(argv[index]));
#else
            arguments.emplace_back(argv[index]);
#endif
        }
        return run(arguments);
    } catch (const kj::AudioCancelled&) {
        std::cerr << "cancelled: Cancelled\n";
        return 130;
    } catch (const kj::Error& error) {
        std::cerr << kj::code_name(error.code) << ": " << error.what() << '\n';
        return 1;
    } catch (const std::filesystem::filesystem_error& error) {
        std::cerr << "io: " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "internal: " << error.what() << '\n';
        return 1;
    }
}
