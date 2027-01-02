#pragma once

#include <kj/project.hpp>
#include <kj/render.hpp>
#include <kj/wave_export.hpp>

#include <functional>
#include <string>
#include <vector>

namespace kj {

class StagedFile;

struct LoopRenderLayout {
    Project project;
    RenderConfig config;
    TickRange source_range;
    std::uint64_t loop_frames{};
    std::vector<std::string> warnings;
};

// Builds the synthetic timeline that repeats the loop range over enough earlier passes to warm up the
// effects, plus one following pass when `passes` is two. The written pass stays at the original tick phase.
LoopRenderLayout prepare_loop_render(const Project&, const RenderConfig&, unsigned passes, std::stop_token);

// Renders a loop pass into the staged file opened by `open`; with `measure_only`, renders no file and
// only measures the written pass for a target pass.
WaveExportResult write_loop_wave(const Project&, const RenderConfig&, const DeviceCatalog&, const WaveExportOptions&,
                                 ExportBuffering, std::stop_token,
                                 const std::function<void(ExportStage, std::uint64_t, std::uint64_t)>& notify,
                                 const std::function<StagedFile&(std::uint64_t bytes)>& open,
                                 double gain_db, bool measure_only);

} // namespace kj
