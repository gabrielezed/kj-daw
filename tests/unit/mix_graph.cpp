// ENGINE-001 phase 1: mix dependency graph structure and sample-identical serial benchmark checks.
#include <kj/composition.hpp>
#include <kj/mix_graph.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <vector>

namespace {
using namespace kj;
namespace fs = std::filesystem;

const DeviceCatalog& catalog() {
    static const DeviceCatalog devices = make_application_devices();
    return devices;
}

fs::path fixtures_dir() { return fs::path(KJ_FIXTURES_DIR); }

void check_dag_invariants(const MixGraph& graph) {
    REQUIRE_FALSE(graph.nodes.empty());
    bool has_master = false;
    for (const auto& node : graph.nodes) {
        CHECK_FALSE(node.id.empty());
        CHECK(node.level < graph.level_count);
        if (node.kind == "master") has_master = true;
    }
    CHECK(has_master);
    for (const auto& edge : graph.edges) {
        REQUIRE(edge.from < graph.nodes.size());
        REQUIRE(edge.to < graph.nodes.size());
        CHECK(edge.from < edge.to);
        CHECK(graph.nodes[edge.from].level < graph.nodes[edge.to].level);
    }
    REQUIRE_FALSE(graph.critical_path.empty());
    CHECK(graph.critical_path.size() == graph.level_count);
    for (std::size_t i = 0; i + 1 < graph.critical_path.size(); ++i) {
        const auto from = graph.critical_path[i], to = graph.critical_path[i + 1];
        const bool connected = std::ranges::any_of(graph.edges, [&](const MixGraphEdge& e) {
            return e.from == from && e.to == to;
        });
        CHECK(connected);
    }
}

Project make_routed_project() {
    Project p{"RoutedGraph", 120'000, 30, {}, {}, 2};
    p.sources.push_back({{1}, "Pulse", {3840}, {
        {{2}, {{0}, {480}, 48, 100}},
        {{3}, {{960}, {480}, 55, 95}},
        {{4}, {{1920}, {960}, 60, 105}},
    }});
    p.groups.push_back({{10}, "Main Bus", -200, {{{11}, "kj.drive", 600, false}}, {}});
    p.groups.push_back({{12}, "Send Bus", -600, {{{13}, "kj.drive", 900, false}}, {}});
    p.master_inserts.push_back({{14}, "kj.drive", 300, false});
    p.master_inserts.push_back({{15}, "kj.drive", 400, true}); // Bypassed: excluded from active graph.

    Track t1{{20}, "Bass", {{{21}, "Pulse", {0}, {3840}, {1}}}, catalog().defaults("kj.poly-synth")};
    t1.output = {10};
    t1.sends.push_back({{28}, {12}, -300});
    t1.inserts.push_back({{22}, "kj.drive", 500, false});
    t1.inserts.push_back({{23}, "kj.drive", 200, true}); // Bypassed.
    t1.automation.push_back({{}, "gain", {{{0}, 0}, {{3840}, -300}}});

    Track t2{{24}, "Lead", {{{25}, "Pulse", {480}, {3840}, {1}}}, catalog().defaults("kj.poly-synth")};
    t2.output = {10};

    Track t3{{26}, "Direct", {{{27}, "Pulse", {960}, {3840}, {1}}}, catalog().defaults("kj.reference-sine")};

    p.tracks.push_back(std::move(t1));
    p.tracks.push_back(std::move(t2));
    p.tracks.push_back(std::move(t3));
    return p;
}

} // namespace

TEST_CASE("Mix graph derives exact nodes, edges and critical paths on existing fixtures", "[unit][audio]") {
    const auto dir = fixtures_dir();
    std::vector<fs::path> fixture_files;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".kj")
            fixture_files.push_back(entry.path());
    }
    fixture_files.push_back(dir / "after-hours" / "after-hours.kj");
    fixture_files.push_back(dir / "yard-signal" / "yard-signal.kj");
    std::ranges::sort(fixture_files);
    REQUIRE(fixture_files.size() >= 7);

    for (const auto& file : fixture_files) {
        INFO("Fixture " << file.filename().string());
        const auto project = load_project(file);
        if (!project.groups.empty()) continue; // The routed cases below check groups and sends.
        const auto plan = prepare_playback(project, 48'000, catalog(), {}, true);
        const auto mix = prepare_mix(project, plan, true);
        const auto graph = build_mix_graph(project, plan, mix);
        check_dag_invariants(graph);

        // Without groups, every sounding track feeds master through its own inserts.
        std::size_t stages = 0, longest = 0;
        for (const auto& route : mix.routes) {
            stages += route.chain.size();
            longest = std::max(longest, route.chain.size());
        }
        CHECK(graph.nodes.size() == plan.tracks.size() + 1 + stages);
        CHECK(graph.edges.size() == plan.tracks.size() + stages);
        if (!plan.tracks.empty()) {
            CHECK(graph.critical_path.size() == 2 + longest);
            CHECK(graph.nodes[graph.critical_path.front()].kind == "track");
            CHECK(graph.nodes[graph.critical_path.back()].kind == "master");
        }

        std::ostringstream json;
        write_mix_graph(json, graph);
        CHECK(json.str().find("\"criticalPathLength\":") != std::string::npos);
        CHECK(json.str().find("\"nodes\":[") != std::string::npos);
        CHECK(json.str().find("\"edges\":[") != std::string::npos);
    }
}

TEST_CASE("Mix graph models track inserts, groups, sends, master inserts and skips bypassed slots", "[unit]") {
    const auto project = make_routed_project();
    const auto plan = prepare_playback(project, 48'000, catalog(), {}, true);
    const auto mix = prepare_mix(project, plan, true);
    const auto graph = build_mix_graph(project, plan, mix);
    check_dag_invariants(graph);

    // Active nodes: 3 tracks + 1 active track insert + 2 groups + 2 group inserts + master + 1 active master insert = 10.
    CHECK(graph.nodes.size() == 10);
    // Active edges:
    //   track:20 -> track:20/insert:22 (insert)
    //   track:20/insert:22 -> group:10 (main)
    //   track:20/insert:22 -> group:12 (send)
    //   track:24 -> group:10 (main)
    //   track:26 -> master (main)
    //   group:10 -> group:10/insert:11 (insert)
    //   group:12 -> group:12/insert:13 (insert)
    //   group:10/insert:11 -> master (main)
    //   group:12/insert:13 -> master (main)
    //   master -> master/insert:14 (insert)
    CHECK(graph.edges.size() == 10);
    // Longest node path: track:20 -> track:20/insert:22 -> group:10 -> group:10/insert:11 -> master -> master/insert:14 (6 nodes).
    CHECK(graph.critical_path.size() == 6);
    CHECK(graph.nodes[graph.critical_path[0]].id == "track:20");
    CHECK(graph.nodes[graph.critical_path[1]].id == "track:20/insert:22");
    CHECK(graph.nodes[graph.critical_path[4]].id == "master");
    CHECK(graph.nodes[graph.critical_path[5]].id == "master/insert:14");
    const bool has_send_edge = std::ranges::any_of(graph.edges, [&](const MixGraphEdge& e) {
        return e.kind == "send" && graph.nodes[e.from].id == "track:20/insert:22" &&
               graph.nodes[e.to].id == "group:12";
    });
    CHECK(has_send_edge);
    // Bypassed inserts (slot 15 and slot 23) must not appear.
    CHECK(std::ranges::none_of(graph.nodes, [](const MixGraphNode& n) { return n.slot == 15 || n.slot == 23; }));
}

TEST_CASE("Benchmark serial render matches normal production render sample by sample", "[audio]") {
    const auto dir = fixtures_dir();
    const std::vector<std::pair<std::string, Project>> cases{
        {"evening-study", load_project(dir / "evening-study.kj")},
        {"harbor-signals", load_project(dir / "harbor-signals.kj")},
        {"lantern-crossing", load_project(dir / "lantern-crossing.kj")},
        {"copper-coast", load_project(dir / "copper-coast.kj")},
        {"evening-desktop", load_project(dir / "evening-desktop.kj")},
        {"after-hours", load_project(dir / "after-hours" / "after-hours.kj")},
        {"yard-signal", load_project(dir / "yard-signal" / "yard-signal.kj")},
        {"routed-synthetic", make_routed_project()},
    };

    for (const auto& [name, project] : cases) {
        INFO("Fixture " << name);
        const RenderConfig config{48'000, {}, true};
        const auto normal = render_production_signal(project, config, catalog());
        const auto bench = benchmark_mix(project, config, catalog(), /*capture_pcm=*/true);

        CHECK(bench.sample_rate == 48'000);
        CHECK(bench.frames == normal.audio.frame_count());
        REQUIRE(bench.pcm.size() == normal.audio.stereo.size());
        CHECK(bench.pcm == normal.audio.stereo);

        CHECK(bench.blocks > 0);
        CHECK(bench.timings.size() == bench.graph.nodes.size());
        CHECK(bench.total_node_nanos >= bench.critical_path_nanos);
        CHECK(bench.theoretical_speedup >= 1.0);
        CHECK_FALSE(bench.critical_path.empty());

        std::ostringstream json;
        write_mix_benchmark(json, bench);
        const auto text = json.str();
        CHECK(text.find("\"theoreticalSpeedup\":") != std::string::npos);
        CHECK(text.find("\"totalNodeMicros\":") != std::string::npos);
        CHECK(text.find("\"criticalPathMicros\":") != std::string::npos);
    }
}
