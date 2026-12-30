#pragma once

#include <kj/atomic_file.hpp>
#include <kj/wave_export.hpp>

#include <functional>

namespace kj {

// Renders the master mix of a project into the staged file that `open` returns for a size, and seals it.
WaveExportResult write_production_wave(const Project&, const RenderConfig&, const DeviceCatalog&, const WaveExportOptions&, ExportBuffering,
                                       std::stop_token, const std::function<void(ExportStage, std::uint64_t, std::uint64_t)>& notify,
                                       const std::function<StagedFile&(std::uint64_t bytes)>& open);

} // namespace kj
