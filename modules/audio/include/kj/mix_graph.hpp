#pragma once

#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <limits>
#include <stop_token>
#include <string>
#include <vector>

namespace kj {

inline constexpr std::size_t no_graph_index = std::numeric_limits<std::size_t>::max();

struct MixGraphNode {
    std::string id;
    std::string kind;   // "track", "insert", "group", "master"
    std::string label;
    std::uint64_t owner{};
    std::uint64_t slot{};
    std::uint64_t latency{};
    std::size_t level{};
    std::size_t channel{no_graph_index};
    std::size_t group{no_graph_index};
    std::size_t stage{no_graph_index};
};

struct MixGraphEdge {
    std::size_t from{};
    std::size_t to{};
    std::string kind;   // "insert", "main", "send"
    std::uint64_t delay{};
};

struct MixGraph {
    std::vector<MixGraphNode> nodes;
    std::vector<MixGraphEdge> edges;
    std::vector<std::size_t> critical_path;
    std::size_t level_count{};
    std::uint64_t compensation_frames{};
};

struct MixNodeTiming {
    std::size_t node{};
    std::uint64_t nanos{};
    std::uint64_t calls{};
};

struct MixBenchmark {
    MixGraph graph;
    unsigned sample_rate{};
    std::uint64_t frames{};
    std::uint64_t blocks{};
    std::uint64_t wall_nanos{};
    std::uint64_t total_node_nanos{};
    std::uint64_t critical_path_nanos{};
    double theoretical_speedup{1.0};
    std::vector<std::size_t> critical_path;
    std::vector<MixNodeTiming> timings;
    std::vector<std::int16_t> pcm;
    // ENGINE-001 phase 2 scheduler measurements.
    unsigned workers{1};
    unsigned block_frames{playback_block};
    bool scheduled{};
    std::uint64_t serial_wall_nanos{};
    double real_speedup{1.0};
    double efficiency{1.0};
    std::uint64_t p50_nanos{}, p99_nanos{}, max_nanos{};
    std::uint64_t serial_p50_nanos{}, serial_p99_nanos{}, serial_max_nanos{};
    std::size_t workspace_bytes{};
};

// Preallocated per-node timing table used by offline benchmarking (never used on the live audio callback).
struct MixProfile {
    std::vector<std::uint64_t> nanos;
    std::vector<std::uint64_t> calls;
    std::vector<std::size_t> track_node;
    std::vector<std::vector<std::size_t>> track_insert_nodes;
    std::vector<std::size_t> group_node;
    std::vector<std::vector<std::size_t>> group_insert_nodes;
    std::size_t master_node{no_graph_index};
    std::vector<std::size_t> master_insert_nodes;
};

MixGraph build_mix_graph(const Project&, const PlaybackPlan&, const MixPlan&);

// Runs the exact same serial mix as mix_stereo while recording per-node steady_clock durations.
bool mix_stereo_profiled(const PlaybackPlan&, const MixPlan&, std::uint64_t first, std::span<float> left,
                         std::span<float> right, MixScratch&, MixProfile& profile,
                         std::span<StereoLevel> peaks = {}, const MixRamp& ramp = {},
                         EffectTap* tap = nullptr) noexcept;

MixBenchmark benchmark_mix(const Project&, const RenderConfig&, const DeviceCatalog&,
                           bool capture_pcm = false, std::stop_token = {});
MixBenchmark benchmark_mix(const Project&, const RenderConfig&, const DeviceCatalog&,
                           bool capture_pcm, std::stop_token, unsigned workers, unsigned block_frames);

void write_mix_graph(std::ostream&, const MixGraph&);
void write_mix_benchmark(std::ostream&, const MixBenchmark&);

} // namespace kj
