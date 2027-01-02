#pragma once

#include <kj/atomic_file.hpp>
#include <kj/wave_export.hpp>

#include <functional>

namespace kj {

class StagedFile;
std::size_t schedule_bytes(const ProductionRender& render);

// Renders the master mix of a project into the staged file that `open` returns for a size, and seals it.
// With `measure_only`, renders no file and only measures the final length and levels for a target pass.
// `gain_db` scales the mix before peak checks, trimming, measurement and encoding.
WaveExportResult write_production_wave(const Project&, const RenderConfig&, const DeviceCatalog&, const WaveExportOptions&, ExportBuffering,
                                       std::stop_token, const std::function<void(ExportStage, std::uint64_t, std::uint64_t)>& notify,
                                       const std::function<StagedFile&(std::uint64_t bytes)>& open,
                                       double gain_db = 0.0, bool measure_only = false);

} // namespace kj
