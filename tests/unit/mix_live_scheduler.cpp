// ENGINE-001 phase 2 stage 4: live deadline fallback, scheduler counters and no allocation.
#include <kj/composition.hpp>
#include <kj/mix_execution.hpp>
#include <kj/mix_pool.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include "../../providers/vst3/block_link.hpp"
#include "mix_test_helpers.hpp"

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
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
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
    options.active_spin = std::chrono::milliseconds(100);
    MixPool pool(options);
    REQUIRE(kj::test::warm_mix_helpers(pool));
    const auto baseline = pool.stats();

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
    CHECK(fallback.scheduledBlocks - baseline.scheduledBlocks == 1);
    CHECK(fallback.deadlineFallbacks - baseline.deadlineFallbacks == 1);
    CHECK(fallback.helperNodes == baseline.helperNodes);
    CHECK(fallback.callerNodes > baseline.callerNodes);

    Rendered live(project, true, rate), live_reference(project, true, rate);
    prepare_mix_workers(live.mix, 4);
    const auto live_end = live.plan.frames + live.mix.latency;
    REQUIRE(live_end == live_reference.plan.frames + live_reference.mix.latency);
    std::uint64_t frame = 0;
    std::size_t live_blocks = 0;
    while (frame < live_end) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(64, live_end - frame));
        std::array<float, playback_block> ll{}, lr{}, bl{}, br{};
        live.scratch->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        const bool live_valid = mix_stereo(live.plan, live.mix, frame, std::span(ll).first(count),
            std::span(lr).first(count), *live.scratch, live.peaks, {}, nullptr, &pool);
        const bool live_reference_valid = mix_stereo_reference(live_reference.plan, live_reference.mix, frame,
            std::span(bl).first(count), std::span(br).first(count), *live_reference.scratch, live_reference.peaks);
        REQUIRE(live_valid == live_reference_valid);
        REQUIRE(live_valid);
        require_same_block(ll, bl, count, live.peaks, live_reference.peaks);
        require_same_block(lr, br, count, live.peaks, live_reference.peaks);
        frame += count;
        ++live_blocks;
        if (pool.stats().helperNodes > fallback.helperNodes) break;
    }
    const auto used = pool.stats();
    CHECK(used.scheduledBlocks - baseline.scheduledBlocks == 1 + live_blocks);
    CHECK(used.deadlineFallbacks - baseline.deadlineFallbacks == 1);
    CHECK(used.helperNodes > fallback.helperNodes);
    CHECK(used.callerNodes + used.helperNodes > fallback.callerNodes);
}

TEST_CASE("Live deadlines expiring in the middle of a block stay bit exact on evening-desktop at 48 kHz",
          "[unit][audio][live-scheduler]") {
    const auto project = load_project(fs::path(KJ_FIXTURES_DIR) / "evening-desktop.kj");
    REQUIRE(project.tracks.size() == 6);
    constexpr unsigned rate = 48'000;
    Rendered scheduled(project, true, rate), reference(project, true, rate);
    prepare_mix_workers(scheduled.mix, 4);
    MixPoolOptions options;
    options.workers = 4;
    options.active_spin = std::chrono::milliseconds(100);
    MixPool pool(options);
    REQUIRE(kj::test::warm_mix_helpers(pool));
    const auto baseline = pool.stats();
    constexpr std::array<double, 8> fractions{0.25, 0.5, 0.75, 0.9, 1.25, 1.5, 2.0, -1.0};
    const auto end = scheduled.plan.frames + scheduled.mix.latency;
    REQUIRE(end == reference.plan.frames + reference.mix.latency);
    // A short window where the six tracks overlap (tick 15,360 has Pluck entering).
    const auto from = scheduled.plan.timing.frame(Tick{15360}).value;
    const auto until = std::min(end, from + 8192);
    REQUIRE(until > from + 1024);
    auto previous = std::chrono::microseconds(100);
    std::size_t index = 0;
    auto frame = from;
    int passes = 0;
    for (;;) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(64, end - frame));
        std::array<float, playback_block> sl{}, sr{}, rl{}, rr{};
        std::ranges::fill(scheduled.peaks, StereoLevel{});
        std::ranges::fill(reference.peaks, StereoLevel{});
        const auto fraction = fractions[index % fractions.size()];
        if (fraction < 0.0)
            scheduled.scratch->deadline = std::chrono::steady_clock::now() - std::chrono::nanoseconds(1);
        else
            scheduled.scratch->deadline = std::chrono::steady_clock::now() +
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(previous * fraction);
        const auto started = std::chrono::steady_clock::now();
        const bool scheduled_valid = mix_stereo(scheduled.plan, scheduled.mix, frame, std::span(sl).first(count),
            std::span(sr).first(count), *scheduled.scratch, scheduled.peaks, {}, nullptr, &pool);
        const bool reference_valid = mix_stereo_reference(reference.plan, reference.mix, frame,
            std::span(rl).first(count), std::span(rr).first(count), *reference.scratch, reference.peaks);
        previous = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started);
        REQUIRE(scheduled_valid == reference_valid);
        require_same_block(sl, rl, count, scheduled.peaks, reference.peaks);
        require_same_block(sr, rr, count, scheduled.peaks, reference.peaks);
        for (std::size_t i = 0; i < scheduled.outputs.size(); ++i) {
            CHECK(std::memcmp(scheduled.outputs[i].left.data(), reference.outputs[i].left.data(),
                              playback_block * sizeof(float)) == 0);
            CHECK(std::memcmp(scheduled.outputs[i].right.data(), reference.outputs[i].right.data(),
                              playback_block * sizeof(float)) == 0);
            CHECK(std::memcmp(scheduled.sources[i].left.data(), reference.sources[i].left.data(),
                              playback_block * sizeof(float)) == 0);
            CHECK(std::memcmp(scheduled.sources[i].right.data(), reference.sources[i].right.data(),
                              playback_block * sizeof(float)) == 0);
        }
        ++index;
        frame += count;
        if (frame < until) continue;
        if (pool.stats().helperNodes > baseline.helperNodes || ++passes >= 32) break;
        frame = from;
        std::this_thread::yield();
    }
    const auto stats = pool.stats();
    CHECK(stats.scheduledBlocks > baseline.scheduledBlocks);
    CHECK(stats.helperNodes > baseline.helperNodes);
    CHECK(stats.deadlineFallbacks > baseline.deadlineFallbacks);
}

TEST_CASE("Parallel callback with a future deadline allocates nothing on caller or helpers",
          "[unit][audio][live-scheduler]") {
    const auto& devices = test_devices();
    const auto project = four_track_project(devices);
    constexpr unsigned rate = 8'000;
    Rendered live(project, true, rate);
    prepare_mix_workers(live.mix, 4);
    MixPoolOptions options;
    options.workers = 4;
    options.active_spin = std::chrono::milliseconds(100);
    MixPool pool(options);
    REQUIRE(kj::test::warm_mix_helpers(pool));
    std::array<float, playback_block> left{}, right{};
    const auto end = live.plan.frames + live.mix.latency;
    const auto play = [&](std::uint64_t frame) {
        live.scratch->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        REQUIRE(mix_stereo(live.plan, live.mix, frame, std::span(left).first(256), std::span(right).first(256),
            *live.scratch, live.peaks, {}, nullptr, &pool));
    };
    // Let a helper join an actual mix block first, then count allocations over a run where
    // helpers certainly process nodes.
    const auto warm = pool.stats();
    std::uint64_t frame = 0;
    std::size_t played = 0;
    while (pool.stats().helperNodes == warm.helperNodes && played < 512) {
        if (frame >= end) frame = 0;
        play(frame);
        frame += 256;
        ++played;
        if (pool.stats().helperNodes == warm.helperNodes) std::this_thread::yield();
    }
    REQUIRE(pool.stats().helperNodes > warm.helperNodes);
    const auto before = pool.stats();
    begin_allocation_count();
    std::size_t counted = 0;
    while (counted < 16 || (pool.stats().helperNodes == before.helperNodes && counted < 512)) {
        if (frame >= end) frame = 0;
        play(frame);
        frame += 256;
        ++counted;
    }
    const auto allocations = end_allocation_count();
    const auto after = pool.stats();
    CHECK(allocations == 0);
    CHECK(after.scheduledBlocks > before.scheduledBlocks);
    CHECK(after.helperNodes > before.helperNodes);
    CHECK(after.deadlineFallbacks == before.deadlineFallbacks);
}

namespace {

using namespace kj::vst3::isolation;

struct LinkPort {
    Signal signal{Signal::ready};
    Request sent{};
    std::chrono::milliseconds stall{};
    bool send(const Request& request) noexcept {
        sent = request;
        return true;
    }
    Signal read(Result& result, Wait wait) noexcept {
        if (signal == Signal::pending && wait == Wait::live && stall.count() > 0)
            std::this_thread::sleep_for(stall);
        if (signal == Signal::ready) {
            result.head = header<Result>(Kind::result, sent.head.sequence);
            result.frames = sent.frames;
            result.pcm = sent.pcm;
        }
        return signal;
    }
};

struct IsolatedLink {
    BlockLink link;
    LinkPort port;
    LiveHealth monitor;

    IsolatedLink() {
        Start start{};
        start.head = header<Start>(Kind::start, 1);
        start.parent = 1;
        start.child = 2;
        start.block = 256;
        start.rate = 48'000;
        start.preset_bytes = device_max_opaque;
        start.class_id.fill('a');
        start.preset.fill('b');
        const Ready ready{header<Ready>(Kind::ready, 1), 2, 2, 2048, 0, 0};
        REQUIRE(link.activate(start, ready));
    }

    void process(std::chrono::steady_clock::time_point deadline, std::span<float> left, std::span<float> right) noexcept {
        ProcessorContext context{0, {}, 120'000, 4, 4, false};
        context.deadline = deadline;
        link.process(port, context, {}, left, right);
        const auto status = link.status();
        const auto reason = status.reason == Reason::deadline ? ProcessorFault::timeout :
                            status.reason == Reason::exited ? ProcessorFault::exited :
                            status.reason == Reason::protocol ? ProcessorFault::invalid_reply :
                            status.reason == Reason::io ? ProcessorFault::communication : ProcessorFault::none;
        monitor.latch(reason);
    }
};

} // namespace

TEST_CASE("An isolated plug-in that crashes or hangs while workers run returns bounded and blames only that link",
          "[unit][audio][live-scheduler]") {
    constexpr int node_count = 6;
    std::vector<std::unique_ptr<IsolatedLink>> links;
    for (int i = 0; i < node_count; ++i) links.push_back(std::make_unique<IsolatedLink>());
    links[0]->port.signal = Signal::exited; // Crash.
    links[1]->port.signal = Signal::pending; // Hang.
    links[1]->port.stall = std::chrono::milliseconds(2);
    std::array<std::atomic<int>, node_count> visits{};
    for (auto& visit : visits) visit.store(0);
    MixExecution graph;
    graph.nodes.resize(node_count);
    for (int i = 0; i < node_count; ++i) {
        graph.nodes[i].kind = MixNodeKind::track;
        graph.nodes[i].index = static_cast<std::uint32_t>(i);
    }
    const std::vector<std::uint8_t> active(node_count, 1);
    MixPoolOptions options;
    options.workers = 4;
    MixPool pool(options);
    // The callback deadline advances across blocks so the hang detector sees 500 ms of callbacks.
    const auto base = std::chrono::steady_clock::now();
    for (int block = 0; block < 4; ++block) {
        const auto deadline = block == 0 ? base + std::chrono::milliseconds(50)
            : base + std::chrono::milliseconds(50 + block * 300);
        struct Context {
            std::vector<std::unique_ptr<IsolatedLink>>* links;
            std::array<std::atomic<int>, node_count>* visits;
            std::chrono::steady_clock::time_point deadline;
        } context{&links, &visits, deadline};
        const auto started = std::chrono::steady_clock::now();
        REQUIRE(pool.run(graph, active, &context, [](void* raw, unsigned, std::uint32_t node) noexcept {
            auto& self = *static_cast<Context*>(raw);
            auto& link = *(*self.links)[node];
            std::array<float, 64> left{}, right{};
            link.process(self.deadline, left, right);
            self.visits->at(node).fetch_add(1, std::memory_order_relaxed);
        }));
        const auto elapsed = std::chrono::steady_clock::now() - started;
        CHECK(elapsed < std::chrono::milliseconds(200));
    }
    for (const auto& visit : visits) CHECK(visit.load() == 4);
    CHECK(links[0]->monitor.fault.load() == ProcessorFault::exited);
    CHECK(links[0]->monitor.faults.load() == 1);
    CHECK(links[1]->monitor.fault.load() == ProcessorFault::timeout);
    CHECK(links[1]->monitor.faults.load() == 1);
    for (int i = 2; i < node_count; ++i) {
        CHECK(links[i]->monitor.fault.load() == ProcessorFault::none);
        CHECK(links[i]->monitor.faults.load() == 0);
    }
    const auto stats = pool.stats();
    CHECK(stats.scheduledBlocks == 4);
    CHECK(stats.helperNodes > 0);
}

namespace {

Project light_project(const DeviceCatalog& devices, int tracks) {
    std::uint64_t next_id = 3;
    Project project{"Light", 120'000, 1, {}};
    MidiSource source;
    source.id = SourceId{1};
    source.name = "One note";
    source.length = Tick{960};
    Note note;
    note.id = NoteId{next_id++};
    note.data = {Tick{0}, Tick{960}, 60, 80};
    source.notes.push_back(note);
    project.sources.push_back(std::move(source));
    project.next_source_id = 2;
    for (int i = 0; i < tracks; ++i) {
        Track track;
        track.id = TrackId{next_id++};
        track.name = "Track " + std::to_string(i + 1);
        track.instrument = devices.defaults("kj.poly-synth");
        track.clips.push_back(MidiClip{ClipId{next_id++}, "Clip", {0}, Tick{960}, {1}});
        project.tracks.push_back(std::move(track));
    }
    project.next_id = next_id;
    validate(project);
    return project;
}

} // namespace

TEST_CASE("Four almost idle tracks stay serial while three heavy tracks use the scheduler",
          "[unit][audio][live-scheduler]") {
    const auto& devices = test_devices();
    constexpr unsigned rate = 8'000;
    {
        const auto project = light_project(devices, 4);
        Rendered rendered(project, true, rate);
        prepare_mix_workers(rendered.mix, 4);
        MixPoolOptions options;
        options.workers = 4;
        MixPool pool(options);
        std::array<float, playback_block> left{}, right{};
        rendered.scratch->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        REQUIRE(mix_stereo(rendered.plan, rendered.mix, 0, std::span(left).first(64),
            std::span(right).first(64), *rendered.scratch, rendered.peaks, {}, nullptr, &pool));
        const auto stats = pool.stats();
        CHECK(stats.scheduledBlocks == 0);
        CHECK(stats.serialBlocks == 1);
    }
    {
        const auto project = four_track_project(devices, 3);
        Rendered rendered(project, true, rate);
        prepare_mix_workers(rendered.mix, 4);
        MixPoolOptions options;
        options.workers = 4;
        options.active_spin = std::chrono::milliseconds(100);
        MixPool pool(options);
        REQUIRE(kj::test::warm_mix_helpers(pool));
        const auto baseline = pool.stats();
        std::array<float, playback_block> left{}, right{};
        const auto end = rendered.plan.frames + rendered.mix.latency;
        std::uint64_t frame = 0;
        std::size_t blocks = 0;
        while (blocks < 1'024) {
            if (frame >= end) frame = 0;
            rendered.scratch->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            REQUIRE(mix_stereo(rendered.plan, rendered.mix, frame,
                std::span(left).first(256), std::span(right).first(256), *rendered.scratch, rendered.peaks,
                {}, nullptr, &pool));
            frame += 256;
            ++blocks;
            if (blocks >= 32 && pool.stats().helperNodes > baseline.helperNodes) break;
            if (pool.stats().helperNodes == baseline.helperNodes) std::this_thread::yield();
        }
        const auto stats = pool.stats();
        CHECK(stats.scheduledBlocks > baseline.scheduledBlocks);
        CHECK(stats.helperNodes > baseline.helperNodes);
    }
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
