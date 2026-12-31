// ENGINE-001 phase 2 stage 4: live deadline fallback, scheduler counters and no allocation.
#include <kj/composition.hpp>
#include <kj/mix_execution.hpp>
#include <kj/mix_pool.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <thread>
#include <vector>

void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;
namespace fs = std::filesystem;

MixExecution deadline_graph(std::size_t parallel_tracks) {
    MixExecution graph;
    graph.nodes.resize(parallel_tracks + 1);
    graph.master_node = static_cast<std::uint32_t>(parallel_tracks);
    for (std::size_t i = 0; i < parallel_tracks; ++i) {
        graph.nodes[i].kind = MixNodeKind::track;
        graph.nodes[i].index = static_cast<std::uint32_t>(i);
        graph.nodes[i].successors.push_back(graph.master_node);
    }
    graph.nodes[graph.master_node].kind = MixNodeKind::master;
    graph.nodes[graph.master_node].index = 0;
    for (std::size_t i = 0; i < parallel_tracks; ++i) graph.nodes[graph.master_node].predecessors.push_back(static_cast<std::uint32_t>(i));
    graph.nodes[graph.master_node].predecessor_count = static_cast<std::uint32_t>(parallel_tracks);
    graph.serial_order.resize(graph.nodes.size());
    for (std::uint32_t i = 0; i < graph.nodes.size(); ++i) graph.serial_order[i] = i;
    return graph;
}

struct CountProbe {
    const MixExecution* graph{};
    std::vector<std::atomic<int>> runs;
    std::vector<std::atomic<int>> done;
    std::atomic<int> order_errors{0};

    explicit CountProbe(const MixExecution& execution) : graph(&execution), runs(execution.nodes.size()), done(execution.nodes.size()) {
        for (std::size_t i = 0; i < runs.size(); ++i) {
            runs[i].store(0);
            done[i].store(0);
        }
    }
};

void count_node(void* raw, unsigned, std::uint32_t node) noexcept {
    auto& probe = *static_cast<CountProbe*>(raw);
    for (const auto predecessor : probe.graph->nodes[node].predecessors)
        if (probe.done[predecessor].load(std::memory_order_acquire) == 0)
            probe.order_errors.fetch_add(1, std::memory_order_relaxed);
    probe.runs[node].fetch_add(1, std::memory_order_relaxed);
    probe.done[node].store(1, std::memory_order_release);
}

void check_probe(const CountProbe& probe) {
    REQUIRE(probe.order_errors.load() == 0);
    for (const auto& runs : probe.runs) CHECK(runs.load() == 1);
}

const DeviceCatalog& test_devices() {
    static const auto devices = make_application_devices();
    return devices;
}

struct Rendered {
    PlaybackPlan plan;
    MixPlan mix;
    std::unique_ptr<MixScratch> scratch = std::make_unique<MixScratch>();
    std::vector<StereoBlock> outputs, sources;
    std::vector<StereoLevel> peaks;

    Rendered(const Project& project, bool offline, unsigned rate)
        : plan(prepare_playback(project, rate, test_devices(), {}, offline)),
          mix(prepare_mix(project, plan, true)) {
        outputs.resize(plan.tracks.size() + mix.groups.size() + 1);
        sources.resize(outputs.size());
        peaks.resize(outputs.size());
        scratch->outputs = outputs;
        scratch->sources = sources;
    }
};

std::uint32_t bits(float value) noexcept { return std::bit_cast<std::uint32_t>(value); }

void require_same_block(const std::array<float, playback_block>& a, const std::array<float, playback_block>& b,
                        std::size_t count, std::span<StereoLevel> peaks_a, std::span<StereoLevel> peaks_b) {
    CHECK(std::memcmp(a.data(), b.data(), count * sizeof(float)) == 0);
    for (std::size_t i = 0; i < peaks_a.size(); ++i) {
        CHECK(bits(peaks_a[i].left) == bits(peaks_b[i].left));
        CHECK(bits(peaks_a[i].right) == bits(peaks_b[i].right));
    }
}

Project four_track_project(const DeviceCatalog& devices, int tracks = 4) {
    std::uint64_t next_id = 3;
    Project project{"Live Multicore", 120'000, 1, {}};
    MidiSource source;
    source.id = SourceId{1};
    source.name = "Chord";
    source.length = Tick{3840};
    for (int pitch = 0; pitch < 4; ++pitch) {
        Note note;
        note.id = NoteId{next_id++};
        note.data = {Tick{0}, Tick{3840}, 48u + static_cast<unsigned>(pitch * 5), 100};
        source.notes.push_back(note);
    }
    project.sources.push_back(std::move(source));
    project.next_source_id = 2;
    for (int i = 0; i < tracks; ++i) {
        Track track;
        track.id = TrackId{next_id++};
        track.name = "Track " + std::to_string(i + 1);
        track.instrument = devices.defaults("kj.poly-synth");
        track.clips.push_back(MidiClip{ClipId{next_id++}, "Clip", {0}, Tick{3840}, {1}});
        project.tracks.push_back(std::move(track));
    }
    project.next_id = next_id;
    validate(project);
    return project;
}

} // namespace

TEST_CASE("Expired scheduler deadline falls back to worker 0 without helpers running nodes",
          "[unit][audio][live-scheduler]") {
    const auto graph = deadline_graph(4);
    const std::vector<std::uint8_t> active(graph.nodes.size(), 1);
    MixPoolOptions options;
    options.workers = 4;
    MixPool pool(options);
    CountProbe probe(graph);
    const auto deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    REQUIRE(pool.run(graph, active, &probe, count_node, deadline));
    check_probe(probe);
    const auto stats = pool.stats();
    CHECK(stats.scheduledBlocks == 1);
    CHECK(stats.deadlineFallbacks == 1);
    CHECK(stats.helperNodes == 0);
    CHECK(stats.callerNodes == graph.nodes.size());
}

TEST_CASE("A live deadline with helpers still counts every node once and serial fallback works",
          "[unit][audio][live-scheduler]") {
    const auto graph = deadline_graph(5);
    const std::vector<std::uint8_t> active(graph.nodes.size(), 1);
    MixPoolOptions options;
    options.workers = 4;
    MixPool pool(options);
    for (int repeat = 0; repeat < 20; ++repeat) {
        CountProbe probe(graph);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        REQUIRE(pool.run(graph, active, &probe, count_node, deadline));
        check_probe(probe);
    }
    auto stats = pool.stats();
    CHECK(stats.scheduledBlocks == 20);
    CHECK(stats.deadlineFallbacks == 0);
    CHECK(stats.callerNodes + stats.helperNodes == 20 * graph.nodes.size());
    pool.record_serial();
    stats = pool.stats();
    CHECK(stats.serialBlocks == 1);
}

TEST_CASE("Live scheduler matches the serial reference at an expired and a future deadline",
          "[unit][audio][live-scheduler]") {
    const auto& devices = test_devices();
    const auto project = four_track_project(devices);
    constexpr unsigned rate = 8'000;
    Rendered scheduled(project, true, rate), reference(project, true, rate);
    prepare_mix_workers(scheduled.mix, 4);
    MixPoolOptions options;
    options.workers = 4;
    MixPool pool(options);

    std::array<float, playback_block> sl{}, sr{}, rl{}, rr{};
    scheduled.scratch->deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    begin_allocation_count();
    const bool scheduled_valid = mix_stereo(scheduled.plan, scheduled.mix, 0, std::span(sl).first(64),
        std::span(sr).first(64), *scheduled.scratch, scheduled.peaks, {}, nullptr, &pool);
    const auto allocations = end_allocation_count();
    const bool reference_valid = mix_stereo_reference(reference.plan, reference.mix, 0, std::span(rl).first(64),
        std::span(rr).first(64), *reference.scratch, reference.peaks);
    REQUIRE(scheduled_valid == reference_valid);
    CHECK(scheduled_valid);
    CHECK(allocations == 0);
    require_same_block(sl, rl, 64, scheduled.peaks, reference.peaks);
    require_same_block(sr, rr, 64, scheduled.peaks, reference.peaks);
    const auto fallback = pool.stats();
    CHECK(fallback.scheduledBlocks == 1);
    CHECK(fallback.deadlineFallbacks == 1);
    CHECK(fallback.helperNodes == 0);
    CHECK(fallback.callerNodes > 0);

    Rendered live(project, true, rate), live_reference(project, true, rate);
    prepare_mix_workers(live.mix, 4);
    std::array<float, playback_block> ll{}, lr{}, bl{}, br{};
    live.scratch->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    const bool live_valid = mix_stereo(live.plan, live.mix, 0, std::span(ll).first(64), std::span(lr).first(64),
        *live.scratch, live.peaks, {}, nullptr, &pool);
    const bool live_reference_valid = mix_stereo_reference(live_reference.plan, live_reference.mix, 0,
        std::span(bl).first(64), std::span(br).first(64), *live_reference.scratch, live_reference.peaks);
    REQUIRE(live_valid == live_reference_valid);
    require_same_block(ll, bl, 64, live.peaks, live_reference.peaks);
    require_same_block(lr, br, 64, live.peaks, live_reference.peaks);
    const auto used = pool.stats();
    CHECK(used.scheduledBlocks == 2);
    CHECK(used.deadlineFallbacks == 1);
    CHECK(used.callerNodes + used.helperNodes > fallback.callerNodes);
}

TEST_CASE("Three active tracks stay serial when a live pool is supplied",
          "[unit][audio][live-scheduler]") {
    const auto fixture = load_project(fs::path(KJ_FIXTURES_DIR) / "copper-coast.kj");
    Rendered scheduled(fixture, true, 48'000), reference(fixture, true, 48'000);
    prepare_mix_workers(scheduled.mix, 4);
    MixPoolOptions options;
    options.workers = 4;
    MixPool pool(options);
    std::array<float, playback_block> sl{}, sr{}, rl{}, rr{};
    scheduled.scratch->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    const bool scheduled_valid = mix_stereo(scheduled.plan, scheduled.mix, 0, std::span(sl).first(64),
        std::span(sr).first(64), *scheduled.scratch, scheduled.peaks, {}, nullptr, &pool);
    const bool reference_valid = mix_stereo_reference(reference.plan, reference.mix, 0, std::span(rl).first(64),
        std::span(rr).first(64), *reference.scratch, reference.peaks);
    REQUIRE(scheduled_valid == reference_valid);
    require_same_block(sl, rl, 64, scheduled.peaks, reference.peaks);
    require_same_block(sr, rr, 64, scheduled.peaks, reference.peaks);
    const auto stats = pool.stats();
    CHECK(stats.scheduledBlocks == 0);
    CHECK(stats.serialBlocks == 1);
}
