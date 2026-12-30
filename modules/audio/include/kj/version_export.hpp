#pragma once

#include <kj/song_version.hpp>
#include <kj/wave_export.hpp>

#include <span>
#include <string>
#include <vector>

namespace kj {

inline constexpr std::size_t version_export_max_files = 64;

// VARIANT-004 (ADR-130): several versions of a song delivered together, one master mix file for each.
struct VersionExportFile {
    std::uint64_t id{};
    std::string name, file_name; // "Vocal Up" and "Song - Vocal Up.wav".
    WaveExportResult result{};
};

struct VersionExportResult {
    std::filesystem::path folder;
    WaveExportOptions options;
    unsigned sample_rate{};
    std::vector<VersionExportFile> files;
    std::uint64_t clipped_samples() const noexcept {
        std::uint64_t total{};
        for (const auto& file : files) total += file.result.clipped_samples();
        return total;
    }
    bool effect_tail_truncated() const noexcept {
        for (const auto& file : files) if (file.result.effect_tail_truncated) return true;
        return false;
    }
};

// The file of each version, in order. Names that are equal, also without regard to case, get a number.
std::vector<std::string> version_file_names(std::span<const std::string> names, const std::string& song, AudioFileFormat);

// Renders one version after the other into a new folder, which appears only when all of them are complete. Every file is what
// export_wave would write for that version. `song` starts the name of every file. The caller owns the versions and the
// catalog for the call.
VersionExportResult export_versions(std::span<const ExportVersion>, const RenderConfig&, const DeviceCatalog&,
                                    const std::filesystem::path& folder, const std::string& song, ExportControl&,
                                    const WaveExportOptions&, const std::function<void(ExportProgress)>& progress = {});

} // namespace kj
