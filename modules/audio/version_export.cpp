#include <kj/output_name.hpp>
#include <kj/version_export.hpp>

#include "production_render.hpp"
#include "production_wave.hpp"
#include "wave_writer.hpp"

#include <algorithm>
#include <set>

namespace kj {

std::vector<std::string> version_file_names(std::span<const std::string> names, const std::string& song, AudioFileFormat format) {
    const auto lower = [](std::string text) {
        for (auto& ch : text) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
        return text;
    };
    std::vector<std::string> result;
    std::set<std::string> used;
    const auto start = file_name_part(song, 80);
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto part = file_name_part(names[i], 80);
        if (part.empty()) part = "Version " + std::to_string(i + 1);
        const auto base = start.empty() ? part : start + " - " + part;
        auto name = base;
        for (std::size_t number = 2; !used.insert(lower(name)).second; ++number) name = base + " (" + std::to_string(number) + ")";
        result.push_back(name + std::string(audio_file_extension(format)));
    }
    return result;
}

VersionExportResult export_versions(std::span<const ExportVersion> versions, const RenderConfig& config, const DeviceCatalog& devices,
                                    const std::filesystem::path& folder, const std::string& song, ExportControl& control,
                                    const WaveExportOptions& options, const std::function<void(ExportProgress)>& progress) {
    validate_wave_options(options, true, config.sample_rate);
    if (options.mono || options.loop || has_wave_level_target(options) || options.true_peak_ceiling)
        throw Error(ErrorCode::invalid, "Mono output, loops and level targets apply to one mix, not versions");
    if (versions.empty()) throw Error(ErrorCode::invalid, "Choose at least one version");
    if (versions.size() > version_export_max_files)
        throw Error(ErrorCode::limit, "Choose up to " + std::to_string(version_export_max_files) + " versions");
    if (!config.tracks.empty()) throw Error(ErrorCode::invalid, "Versions hold the whole mix, not chosen tracks");
    auto settings = config;
    settings.production_stereo = true;

    // The lengths before their tails, so that an unusable range is refused before anything renders.
    std::vector<std::uint64_t> expected;
    std::vector<std::string> names;
    for (const auto& version : versions) {
        const auto frames = estimate_wave(*version.project, settings, options).frames;
        if (!frames) throw Error(ErrorCode::invalid, "\"" + version.name + "\" has nothing to render");
        expected.push_back(frames);
        names.push_back(version.name);
    }
    const auto file_names = version_file_names(names, song, options.format);
    VersionExportResult result{AtomicFolder::target(folder), options, config.sample_rate, {}};
    const ExportSlot slot;
    const auto stop = control.stop_.get_token();
    std::uint64_t done{};
    std::optional<AtomicFolder> output;
    for (std::size_t i = 0; i < versions.size(); ++i) {
        std::uint64_t later{};
        for (std::size_t next = i + 1; next < expected.size(); ++next) later += expected[next];
        const auto notify = [&](ExportStage stage, std::uint64_t completed, std::uint64_t total) {
            // Between two files the whole export is still rendering.
            if (i && stage == ExportStage::preparing) { stage = ExportStage::rendering; total = expected[i]; }
            if (stage == ExportStage::finalizing && i + 1 < versions.size()) stage = ExportStage::rendering;
            if (progress) progress({stage, done + completed, done + std::max(completed, total) + later});
            check_audio_stop(stop);
        };
        notify(ExportStage::preparing, 0, 0);
        auto written = write_production_wave(*versions[i].project, settings, devices, options, {}, stop, notify, [&](std::uint64_t bytes) -> StagedFile& {
            if (!output) output.emplace(result.folder, bytes * versions.size());
            return output->add(file_names[i], bytes);
        });
        done += std::max(expected[i], written.frames);
        result.files.push_back({versions[i].id, versions[i].name, file_names[i], std::move(written)});
    }
    output->publish([&] { control.begin_publication(); });
    return result;
}

} // namespace kj
