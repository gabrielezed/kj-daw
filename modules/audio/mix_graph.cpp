#include <kj/mix_graph.hpp>

#include "production_render.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <ostream>
#include <queue>

namespace kj {
namespace {

std::string json_string(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            constexpr char hex[] = "0123456789abcdef";
            out += "\\u00";
            out += hex[(static_cast<unsigned char>(c) >> 4) & 0xF];
            out += hex[static_cast<unsigned char>(c) & 0xF];
        } else {
            out += c;
        }
    }
    return out + '"';
}

struct ActiveInsert {
    SlotId id;
    std::string type;
    std::uint64_t latency{};
};

// Matches prepare_mix() stage filtering in modules/audio/playback.cpp so each active insert
// maps 1-to-1 to the corresponding EffectStage index in route/group/master chains.
std::vector<ActiveInsert> active_inserts(std::uint64_t owner, const std::vector<Insert>& slots,
                                         bool bypass, const PlaybackPlan& plan) {
    std::vector<ActiveInsert> result;
    for (const auto& slot : sounding(slots, bypass && !plan.runs_bypassed)) {
        if (!slot.state.type.empty()) {
            const auto lane = std::ranges::find_if(plan.effect_lanes, [&](const auto& item) {
                return item->owner == owner && item->slot == slot.id;
            });
            if (lane != plan.effect_lanes.end()) result.push_back({slot.id, slot.type, (*lane)->latency});
            continue;
        }
        const auto found = std::ranges::find(plan.effects, slot.type, &EffectProvider::id);
        if (found != plan.effects.end()) result.push_back({slot.id, slot.type, 0});
    }
    return result;
}

std::vector<std::size_t> longest_path(std::size_t node_count, std::span<const MixGraphEdge> edges,
                                      std::span<const std::uint64_t> weights, std::uint64_t& best_weight) {
    best_weight = 0;
    if (node_count == 0) return {};
    std::vector<std::uint64_t> dist(weights.begin(), weights.end());
    std::vector<std::size_t> parent(node_count, no_graph_index);
    // Edges are in strict topological order (from < to).
    for (const auto& edge : edges) {
        const auto candidate = dist[edge.from] + weights[edge.to];
        if (candidate > dist[edge.to]) {
            dist[edge.to] = candidate;
            parent[edge.to] = edge.from;
        }
    }
    std::size_t end = 0;
    for (std::size_t i = 0; i < node_count; ++i) {
        if (dist[i] > dist[end]) end = i;
    }
    best_weight = dist[end];
    std::vector<std::size_t> path;
    for (auto cur = end; cur != no_graph_index; cur = parent[cur]) path.push_back(cur);
    std::ranges::reverse(path);
    return path;
}

// Renumbers the nodes so that every edge points forward. A key can reach back to an earlier channel.
void order_nodes(MixGraph& graph) {
    std::vector<std::vector<std::size_t>> next(graph.nodes.size());
    std::vector<std::size_t> waiting(graph.nodes.size()), position(graph.nodes.size());
    for (const auto& edge : graph.edges) {
        next[edge.from].push_back(edge.to);
        ++waiting[edge.to];
    }
    std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<>> ready;
    for (std::size_t i = 0; i < waiting.size(); ++i) if (!waiting[i]) ready.push(i);
    std::vector<MixGraphNode> nodes;
    nodes.reserve(graph.nodes.size());
    while (!ready.empty()) {
        const auto node = ready.top();
        ready.pop();
        position[node] = nodes.size();
        nodes.push_back(std::move(graph.nodes[node]));
        for (const auto to : next[node]) if (!--waiting[to]) ready.push(to);
    }
    graph.nodes = std::move(nodes);
    for (auto& edge : graph.edges) {
        edge.from = position[edge.from];
        edge.to = position[edge.to];
    }
}

MixProfile make_profile(const MixGraph& graph, const MixPlan& mix) {
    MixProfile profile;
    profile.nanos.assign(graph.nodes.size(), 0);
    profile.calls.assign(graph.nodes.size(), 0);
    profile.track_node.assign(mix.routes.size(), no_graph_index);
    profile.track_insert_nodes.resize(mix.routes.size());
    for (std::size_t c = 0; c < mix.routes.size(); ++c)
        profile.track_insert_nodes[c].assign(mix.routes[c].chain.size(), no_graph_index);
    profile.group_node.assign(mix.groups.size(), no_graph_index);
    profile.group_insert_nodes.resize(mix.groups.size());
    for (std::size_t g = 0; g < mix.groups.size(); ++g)
        profile.group_insert_nodes[g].assign(mix.groups[g].chain.size(), no_graph_index);
    profile.master_insert_nodes.assign(mix.master_chain.size(), no_graph_index);

    for (std::size_t i = 0; i < graph.nodes.size(); ++i) {
        const auto& node = graph.nodes[i];
        if (node.kind == "track" && node.channel < profile.track_node.size()) {
            profile.track_node[node.channel] = i;
        } else if (node.kind == "group" && node.group < profile.group_node.size()) {
            profile.group_node[node.group] = i;
        } else if (node.kind == "master") {
            profile.master_node = i;
        } else if (node.kind == "insert") {
            if (node.channel != no_graph_index && node.channel < profile.track_insert_nodes.size() &&
                node.stage < profile.track_insert_nodes[node.channel].size()) {
                profile.track_insert_nodes[node.channel][node.stage] = i;
            } else if (node.group != no_graph_index && node.group < profile.group_insert_nodes.size() &&
                       node.stage < profile.group_insert_nodes[node.group].size()) {
                profile.group_insert_nodes[node.group][node.stage] = i;
            } else if (node.owner == 0 && node.stage < profile.master_insert_nodes.size()) {
                profile.master_insert_nodes[node.stage] = i;
            }
        }
    }
    return profile;
}

} // namespace

MixGraph build_mix_graph(const Project& project, const PlaybackPlan& plan, const MixPlan& mix) {
    MixGraph graph;
    graph.compensation_frames = mix.latency;

    // Stages that listen to another channel, connected once every channel has its nodes.
    struct Keyed { std::size_t node, feed; };
    std::vector<Keyed> keyed;
    // Returns the delay that aligns the stage's own input with its key.
    const auto listen = [&](std::size_t node, const EffectStage& stage) -> std::uint64_t {
        if (stage.key >= mix.keys.size()) return 0;
        keyed.push_back({node, stage.key});
        return mix.keys[stage.key].wait;
    };

    std::vector<std::size_t> track_heads(mix.routes.size(), no_graph_index), track_tails(mix.routes.size(), no_graph_index);
    for (std::size_t channel = 0; channel < plan.tracks.size() && channel < mix.routes.size(); ++channel) {
        const auto track_id = plan.tracks[channel];
        const auto found = std::ranges::find(project.tracks, track_id, &Track::id);
        const std::string name = found != project.tracks.end() ? found->name : ("Track " + std::to_string(track_id.value));
        const std::string owner_key = "track:" + std::to_string(track_id.value);

        const auto track_idx = graph.nodes.size();
        graph.nodes.push_back({owner_key, "track", name, track_id.value, 0, 0, 0, channel, no_graph_index, no_graph_index});
        auto tail = track_idx;

        if (found != project.tracks.end()) {
            const auto inserts = active_inserts(track_id.value, found->inserts, found->effects_bypass, plan);
            for (std::size_t s = 0; s < inserts.size() && s < mix.routes[channel].chain.size(); ++s) {
                const auto stage_idx = graph.nodes.size();
                graph.nodes.push_back({owner_key + "/insert:" + std::to_string(inserts[s].id.value), "insert",
                                       inserts[s].type, track_id.value, inserts[s].id.value, inserts[s].latency, 0,
                                       channel, no_graph_index, s});
                graph.edges.push_back({tail, stage_idx, "insert", listen(stage_idx, mix.routes[channel].chain[s])});
                tail = stage_idx;
            }
        }
        track_heads[channel] = track_idx;
        track_tails[channel] = tail;
    }

    std::vector<std::size_t> group_heads(mix.groups.size(), no_graph_index);
    std::vector<std::size_t> group_tails(mix.groups.size(), no_graph_index);
    for (std::size_t g = 0; g < mix.groups.size(); ++g) {
        const auto group_id = mix.groups[g].id;
        const auto found = std::ranges::find(project.groups, group_id, &Group::id);
        const std::string name = found != project.groups.end() ? found->name : ("Group " + std::to_string(group_id.value));
        const std::string owner_key = "group:" + std::to_string(group_id.value);

        const auto head = graph.nodes.size();
        graph.nodes.push_back({owner_key, "group", name, group_id.value, 0, 0, 0, no_graph_index, g, no_graph_index});
        group_heads[g] = head;
        auto tail = head;

        if (found != project.groups.end()) {
            const auto inserts = active_inserts(group_id.value, found->inserts, found->effects_bypass, plan);
            for (std::size_t s = 0; s < inserts.size() && s < mix.groups[g].chain.size(); ++s) {
                const auto stage_idx = graph.nodes.size();
                graph.nodes.push_back({owner_key + "/insert:" + std::to_string(inserts[s].id.value), "insert",
                                       inserts[s].type, group_id.value, inserts[s].id.value, inserts[s].latency, 0,
                                       no_graph_index, g, s});
                graph.edges.push_back({tail, stage_idx, "insert", listen(stage_idx, mix.groups[g].chain[s])});
                tail = stage_idx;
            }
        }
        group_tails[g] = tail;
    }

    const auto master_idx = graph.nodes.size();
    graph.nodes.push_back({"master", "master", "Master", 0, 0, 0, 0, no_graph_index, no_graph_index, no_graph_index});
    auto master_tail = master_idx;
    const auto master_inserts = active_inserts(0, project.master_inserts, project.master_effects_bypass, plan);
    for (std::size_t s = 0; s < master_inserts.size() && s < mix.master_chain.size(); ++s) {
        const auto stage_idx = graph.nodes.size();
        graph.nodes.push_back({"master/insert:" + std::to_string(master_inserts[s].id.value), "insert",
                               master_inserts[s].type, 0, master_inserts[s].id.value, master_inserts[s].latency, 0,
                               no_graph_index, no_graph_index, s});
        graph.edges.push_back({master_tail, stage_idx, "insert", listen(stage_idx, mix.master_chain[s])});
        master_tail = stage_idx;
    }

    // Connect track outputs and sends to groups or master.
    for (std::size_t c = 0; c < mix.routes.size(); ++c) {
        const auto& route = mix.routes[c];
        const auto from = track_tails[c];
        if (from == no_graph_index) continue;
        const auto target = route.parent != no_channel ? track_heads[route.parent] : route.output < group_heads.size() ? group_heads[route.output] : master_idx;
        graph.edges.push_back({from, target, "main", route.output_delay});
        for (const auto& send : route.sends)
            if (send.group < group_heads.size()) graph.edges.push_back({from, group_heads[send.group], "send", send.delay});
    }
    // Connect every group tail to master.
    for (std::size_t g = 0; g < mix.groups.size(); ++g)
        graph.edges.push_back({group_tails[g], master_idx, "main", mix.groups[g].output_delay});

    for (const auto& [node, feed] : keyed) {
        const auto& key = mix.keys[feed];
        const auto group = key.source - mix.routes.size();
        const auto from = key.source < track_tails.size() ? track_tails[key.source]
                          : group < group_tails.size() ? group_tails[group] : no_graph_index;
        if (from != no_graph_index) graph.edges.push_back({from, node, "key", key.delay});
    }
    if (!keyed.empty() || !mix.folders.empty()) order_nodes(graph);

    // Sort edges deterministically by (from, to, kind) so topological DP sees edges in causal order.
    std::ranges::sort(graph.edges, [](const MixGraphEdge& a, const MixGraphEdge& b) {
        return std::tie(a.from, a.to, a.kind) < std::tie(b.from, b.to, b.kind);
    });

    // Assign static topological levels (0-based longest path from any source) and node-count critical path.
    for (const auto& edge : graph.edges)
        graph.nodes[edge.to].level = std::max(graph.nodes[edge.to].level, graph.nodes[edge.from].level + 1);
    std::size_t max_level = 0;
    for (const auto& node : graph.nodes) max_level = std::max(max_level, node.level);
    graph.level_count = graph.nodes.empty() ? 0 : max_level + 1;

    std::vector<std::uint64_t> unit_weights(graph.nodes.size(), 1);
    std::uint64_t critical_len = 0;
    graph.critical_path = longest_path(graph.nodes.size(), graph.edges, unit_weights, critical_len);
    return graph;
}

MixBenchmark benchmark_mix(const Project& project, const RenderConfig& input_config, const DeviceCatalog& devices,
                           bool capture_pcm, std::stop_token stop) {
    auto config = input_config;
    config.production_stereo = true;
    const auto render = prepare_production_render(project, config, devices, true, stop);

    MixBenchmark result;
    result.graph = build_mix_graph(project, render.plan, render.mix);
    result.sample_rate = config.sample_rate;
    result.frames = render.end - render.start;

    auto profile = make_profile(result.graph, render.mix);
    MixScratch scratch;
    std::array<float, playback_block> left{}, right{};
    if (capture_pcm) result.pcm.reserve(static_cast<std::size_t>(result.frames * 2));

    const auto retained = !render.plan.processors.empty() || !render.plan.effect_lanes.empty();
    const auto delay = render.mix.latency;
    if (render.mix.compensation) render.mix.compensation->reset();
    const auto start = render.start + delay, end = render.end + delay;

    const auto wall_t0 = std::chrono::steady_clock::now();
    for (auto block = retained ? render.warm_start : start; block < end;) {
        if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Benchmark was cancelled");
        const auto boundary = block < start ? start : end;
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(playback_block, boundary - block));
        if (!mix_stereo_profiled(render.plan, render.mix, block, std::span(left).first(count),
                                 std::span(right).first(count), scratch, profile))
            throw Error(ErrorCode::conflict, "A plug-in changed its latency during the render");
        ++result.blocks;
        if (block < start) {
            block += count;
            continue;
        }
        if (capture_pcm) {
            const auto quantize = [](float sample) {
                return static_cast<std::int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767));
            };
            for (std::size_t i = 0; i < count; ++i) {
                result.pcm.push_back(quantize(left[i]));
                result.pcm.push_back(quantize(right[i]));
            }
        }
        block += count;
    }
    const auto wall_elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - wall_t0).count();
    result.wall_nanos = wall_elapsed > 0 ? static_cast<std::uint64_t>(wall_elapsed) : 0;

    result.timings.reserve(result.graph.nodes.size());
    for (std::size_t i = 0; i < result.graph.nodes.size(); ++i) {
        result.timings.push_back({i, profile.nanos[i], profile.calls[i]});
        result.total_node_nanos += profile.nanos[i];
    }
    result.critical_path = longest_path(result.graph.nodes.size(), result.graph.edges,
                                        profile.nanos, result.critical_path_nanos);
    result.theoretical_speedup = result.critical_path_nanos > 0
        ? static_cast<double>(result.total_node_nanos) / static_cast<double>(result.critical_path_nanos)
        : 1.0;
    return result;
}

void write_mix_graph(std::ostream& out, const MixGraph& graph) {
    out << "{\"nodeCount\":" << graph.nodes.size() << ",\"edgeCount\":" << graph.edges.size()
        << ",\"levelCount\":" << graph.level_count
        << ",\"compensationFrames\":" << graph.compensation_frames
        << ",\"criticalPathLength\":" << graph.critical_path.size() << ",\"criticalPath\":[";
    for (std::size_t i = 0; i < graph.critical_path.size(); ++i)
        out << (i ? "," : "") << json_string(graph.nodes[graph.critical_path[i]].id);
    out << "],\"nodes\":[";
    for (std::size_t i = 0; i < graph.nodes.size(); ++i) {
        const auto& n = graph.nodes[i];
        out << (i ? "," : "") << "{\"id\":" << json_string(n.id) << ",\"kind\":" << json_string(n.kind)
            << ",\"label\":" << json_string(n.label) << ",\"owner\":" << n.owner << ",\"slot\":" << n.slot
            << ",\"latencyFrames\":" << n.latency << ",\"level\":" << n.level << '}';
    }
    out << "],\"edges\":[";
    for (std::size_t i = 0; i < graph.edges.size(); ++i) {
        const auto& e = graph.edges[i];
        out << (i ? "," : "") << "{\"from\":" << json_string(graph.nodes[e.from].id)
            << ",\"to\":" << json_string(graph.nodes[e.to].id)
            << ",\"kind\":" << json_string(e.kind) << ",\"delayFrames\":" << e.delay << '}';
    }
    out << "]}";
}

void write_mix_benchmark(std::ostream& out, const MixBenchmark& bench) {
    const auto micros = [](std::uint64_t ns) { return static_cast<double>(ns) / 1000.0; };
    out << std::fixed << std::setprecision(3)
        << "{\"sampleRateHz\":" << bench.sample_rate << ",\"frames\":" << bench.frames
        << ",\"blocks\":" << bench.blocks << ",\"wallMicros\":" << micros(bench.wall_nanos)
        << ",\"totalNodeMicros\":" << micros(bench.total_node_nanos)
        << ",\"criticalPathMicros\":" << micros(bench.critical_path_nanos)
        << ",\"theoreticalSpeedup\":" << bench.theoretical_speedup << ",\"criticalPath\":[";
    for (std::size_t i = 0; i < bench.critical_path.size(); ++i)
        out << (i ? "," : "") << json_string(bench.graph.nodes[bench.critical_path[i]].id);
    out << "],\"nodes\":[";
    for (std::size_t i = 0; i < bench.timings.size(); ++i) {
        const auto& t = bench.timings[i];
        const auto& n = bench.graph.nodes[t.node];
        const double share = bench.total_node_nanos > 0
            ? static_cast<double>(t.nanos) / static_cast<double>(bench.total_node_nanos)
            : 0.0;
        out << (i ? "," : "") << "{\"id\":" << json_string(n.id) << ",\"kind\":" << json_string(n.kind)
            << ",\"label\":" << json_string(n.label) << ",\"level\":" << n.level
            << ",\"micros\":" << micros(t.nanos) << ",\"calls\":" << t.calls
            << ",\"share\":" << share << '}';
    }
    out << "]}";
}

} // namespace kj
