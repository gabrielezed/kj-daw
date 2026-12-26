#pragma once

#include <kj/frame_range.hpp>
#include <kj/project.hpp>
#include <kj/render_limits.hpp>

#include <filesystem>
#include <optional>
#include <stop_token>

namespace kj {

struct OfflineAudio {
    unsigned sample_rate;
    std::vector<std::int16_t> mono;
    std::vector<std::int16_t> stereo{};
    bool is_stereo{};

    unsigned channels() const noexcept { return is_stereo ? 2 : 1; }
    std::uint64_t frame_count() const noexcept { return is_stereo ? stereo.size() / 2 : mono.size(); }
};

struct TickRange {
    Tick start, end;
};

inline constexpr unsigned render_max_seconds = 120;
inline constexpr unsigned render_min_preroll_seconds = 2;
inline constexpr unsigned render_max_preroll_seconds = 10;
// 40 effects over render_max_seconds at 48 kHz with their pre-roll (ADR-047).
inline constexpr std::uint64_t render_max_note_frames = 256'000'000;
inline constexpr unsigned render_min_rate = 8'000;
inline constexpr unsigned render_max_rate = 192'000;

struct RenderConfig {
    unsigned sample_rate{48'000};
    std::optional<TickRange> range;
    bool production_stereo{};
    class ProcessorDomain* domain{}; // Host outlives the admitted render.
    // Streamed production export only. Unset keeps the tail of a whole arrangement and cuts a range at its end.
    // A range with a tail ends its notes and items at the range end, so later material never sounds in it.
    std::optional<bool> tail{};
    // The arrangement's end, when the project holds only a part of the arrangement that is rendered.
    std::optional<Tick> extent{};
};

struct ReferenceSignal {
    OfflineAudio audio;
    TickRange ticks;
    std::uint64_t start_frame;
    std::uint64_t scheduled_note_frames;
    std::uint64_t over_range_samples;
    std::uint64_t left_over_range{}, right_over_range{};
    std::uint64_t compensation_frames{}; // Plug-in delay drained and discarded beyond the range.
    std::uint64_t effect_tail_frames{};  // Path-summed effect tail appended to a full render.
    bool effect_tail_truncated{};
};

// The tick range of a named section (ADR-052).
TickRange section_range(const Project&, std::string_view name);

// Throws invalid, naming both ticks, when the range ends after the project content.
void require_render_extent(TickRange range, Tick extent);
std::uint64_t render_frame_budget(const RenderConfig& config, const TempoIndex& timing);
// The cancellable entry point accepts a validated immutable project.
ReferenceSignal render_signal(const Project& project, const RenderConfig& config,
                              const DeviceCatalog&, std::stop_token stop = {});
ReferenceSignal render_production_signal(const Project& project, const RenderConfig& config,
                                         const DeviceCatalog&, std::stop_token stop = {});
OfflineAudio render_reference(const Project& project, const DeviceCatalog&, unsigned sample_rate = 48'000);
void save_wave(const std::filesystem::path& path, const OfflineAudio& audio);

} // namespace kj
