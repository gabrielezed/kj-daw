// ENGINE-001 phase 2 stage 2: worker pool and dependency-aware mix scheduling.
#include <kj/composition.hpp>
#include <kj/mix_execution.hpp>
#include <kj/mix_graph.hpp>
#include <kj/mix_pool.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include "mix_generator.hpp"
#include "mix_test_helpers.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace {
using namespace kj;
namespace fs = std::filesystem;

MixExecution make_graph(std::size_t count, std::initializer_list<std::pair<std::uint32_t, std::uint32_t>> edges) {
    MixExecution graph;
    graph.nodes.resize(count);
    graph.master_node = static_cast<std::uint32_t>(count - 1);
    graph.port_count = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        graph.nodes[i].kind = i + 1 == count ? MixNodeKind::master : MixNodeKind::track;
        graph.nodes[i].index = i;
    }
    for (const auto& [from, to] : edges) {
        graph.nodes[from].successors.push_back(to);
        graph.nodes[to].predecessors.push_back(from);
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        std::ranges::sort(graph.nodes[i].predecessors);
        std::ranges::sort(graph.nodes[i].successors);
        graph.nodes[i].predecessor_count = static_cast<std::uint32_t>(graph.nodes[i].predecessors.size());
    }
    graph.serial_order.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) graph.serial_order[i] = i;
    return graph;
}

struct DAGProbe {
    const MixExecution* graph{};
    const std::vector<std::uint8_t>* active{};
    std::vector<std::atomic<int>> runs;
    std::vector<std::atomic<int>> done;
    std::atomic<int> order_failures{0};
    std::atomic<int> worker_mask{0};

    explicit DAGProbe(const MixExecution& execution, const std::vector<std::uint8_t>* active_flags = nullptr)
        : graph(&execution), active(active_flags), runs(execution.nodes.size()), done(execution.nodes.size()) {
        for (std::size_t i = 0; i < runs.size(); ++i) {
            runs[i].store(0);
            done[i].store(0);
        }
    }
};

void probe_node(void* raw, unsigned worker, std::uint32_t node) noexcept {
    auto& probe = *static_cast<DAGProbe*>(raw);
    for (const auto p : probe.graph->nodes[node].predecessors)
        if ((!probe.active || (*probe.active)[p]) && probe.done[p].load(std::memory_order_acquire) == 0)
            probe.order_failures.fetch_add(1, std::memory_order_relaxed);
    probe.runs[node].fetch_add(1, std::memory_order_relaxed);
    if (worker < 31) probe.worker_mask.fetch_or(1 << worker, std::memory_order_relaxed);
    probe.done[node].store(1, std::memory_order_release);
}

MixExecution sample_dag() {
    return make_graph(8, {{0, 2}, {1, 2}, {2, 3}, {2, 4}, {3, 5}, {4, 5}, {5, 6}, {6, 7}});
}

void require_probe(const DAGProbe& probe, std::span<const std::uint8_t> active) {
    REQUIRE(probe.order_failures.load() == 0);
    for (std::size_t i = 0; i < probe.runs.size(); ++i)
        CHECK(probe.runs[i].load() == (active.empty() || active[i] ? 1 : 0));
}

TEST_CASE("Ready scheduler runs every active node once after its predecessors", "[unit][audio][scheduler]") {
    const auto graph = sample_dag();
    const std::vector<std::uint8_t> active(graph.nodes.size(), 1);
    for (const unsigned workers : {1u, 2u, 3u, 4u}) {
        MixPoolOptions options;
        options.workers = workers;
        options.spin_iterations = 50;
        MixPool pool(options);
        for (int repeat = 0; repeat < 20; ++repeat) {
            DAGProbe probe(graph);
            REQUIRE(pool.run(graph, active, &probe, probe_node));
            require_probe(probe, active);
        }
    }
}

TEST_CASE("Scheduler skips inactive nodes and keeps successors runnable", "[unit][audio][scheduler]") {
    const auto graph = sample_dag();
    std::vector<std::uint8_t> active(graph.nodes.size(), 1);
    active[1] = 0;
    active[4] = 0; // Node 5 still becomes ready when its remaining active predecessors are done.
    MixPoolOptions options;
    options.workers = 3;
    MixPool pool(options);
    DAGProbe probe(graph, &active);
    REQUIRE(pool.run(graph, active, &probe, probe_node));
    require_probe(probe, active);
}

TEST_CASE("Pool works with helpers never started, delayed or stopped during a job", "[unit][audio][scheduler]") {
    const auto graph = sample_dag();
    const std::vector<std::uint8_t> active(graph.nodes.size(), 1);
    {
        MixPoolOptions options;
        options.workers = 4;
        options.start_workers = false;
        MixPool pool(options);
        DAGProbe probe(graph);
        REQUIRE(pool.run(graph, active, &probe, probe_node));
        require_probe(probe, active);
    }
    {
        MixPoolOptions options;
        options.workers = 3;
        options.start_delay = std::chrono::milliseconds(60);
        MixPool pool(options);
        DAGProbe first(graph);
        REQUIRE(pool.run(graph, active, &first, probe_node));
        require_probe(first, active);
        // Let the delayed helpers wake after the job closed; they must not touch it.
        std::this_thread::sleep_for(std::chrono::milliseconds(90));
        DAGProbe second(graph);
        REQUIRE(pool.run(graph, active, &second, probe_node));
        require_probe(second, active);
        CHECK(first.runs[7].load() == 1);
    }
    {
        struct StopProbe : DAGProbe {
            std::atomic<bool> started{false};
            explicit StopProbe(const MixExecution& execution) : DAGProbe(execution) {}
        };
        // StopProbe uses the active graph only.
        MixPoolOptions options;
        options.workers = 4;
        MixPool pool(options);
        StopProbe probe(graph);
        std::thread caller([&] {
            REQUIRE(pool.run(graph, active, &probe, [](void* raw, unsigned worker, std::uint32_t node) noexcept {
                auto& self = *static_cast<StopProbe*>(raw);
                if (node == 6) {
                    self.started.store(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                }
                probe_node(raw, worker, node);
            }));
        });
        while (!probe.started.load()) std::this_thread::yield();
        pool.request_stop();
        caller.join();
        require_probe(probe, active);
    }
}

TEST_CASE("Every helper sets FTZ and DAZ before running a node", "[unit][audio][scheduler]") {
    MixExecution graph;
    graph.nodes.resize(4);
    for (std::uint32_t i = 0; i < 4; ++i) graph.nodes[i].kind = MixNodeKind::track;
    const std::vector<std::uint8_t> active(4, 1);
    MixPoolOptions options;
    options.workers = 2;
    MixPool pool(options);
    struct Context { std::atomic<int> mask{0}; std::atomic<int> flags{0}; } context;
    const auto run_node = [](void* raw, unsigned worker, std::uint32_t) noexcept {
        auto& self = *static_cast<Context*>(raw);
        if (worker == 0) {
            // Wait for the helper to take one of the other ready nodes, so a slow or loaded
            // machine cannot make worker 0 finish all nodes before the helper starts.
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while ((self.mask.load(std::memory_order_acquire) & 2) == 0 && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        self.mask.fetch_or(1 << worker, std::memory_order_release);
#if defined(__x86_64__) || defined(_M_X64)
        if ((_mm_getcsr() & 0x8040u) == 0x8040u) self.flags.fetch_or(1 << worker, std::memory_order_release);
#endif
    };
    REQUIRE(pool.run(graph, active, &context, run_node));
    const auto mask = context.mask.load();
    REQUIRE((mask & 3) == 3);
#if defined(__x86_64__) || defined(_M_X64)
    CHECK((context.flags.load() & 3) == 3);
#endif
}

TEST_CASE("Pool helpers that block in atomic wait still complete every node", "[unit][audio][scheduler]") {
    const auto graph = sample_dag();
    const std::vector<std::uint8_t> active(graph.nodes.size(), 1);
    MixPoolOptions options;
    options.workers = 4;
    options.spin_iterations = 0;
    MixPool pool(options);
    for (int repeat = 0; repeat < 20; ++repeat) {
        DAGProbe probe(graph);
        REQUIRE(pool.run(graph, active, &probe, probe_node));
        require_probe(probe, active);
    }
}

namespace {

struct StressProbe {
    std::vector<std::atomic<int>> runs;
    explicit StressProbe(std::size_t count) : runs(count) {
        for (auto& run : runs) run.store(0, std::memory_order_relaxed);
    }
};

void stress_node(void* raw, unsigned, std::uint32_t node) noexcept {
    auto& probe = *static_cast<StressProbe*>(raw);
    probe.runs[node].fetch_add(1, std::memory_order_relaxed);
    int busy = 0;
    const volatile int* const delay = &busy;
    for (int k = 0; k < 60; ++k) (void)*delay;
}

} // namespace

TEST_CASE("Scheduler deadline stress never loses or repeats a node", "[unit][audio][scheduler]") {
    constexpr int node_count = 64;
    MixExecution graph;
    graph.nodes.resize(node_count);
    for (int i = 0; i < node_count; ++i) {
        graph.nodes[i].kind = MixNodeKind::track;
        graph.nodes[i].index = static_cast<std::uint32_t>(i);
    }
    const std::vector<std::uint8_t> active(node_count, 1);
    MixPoolOptions options;
    options.workers = 4;
    options.active_spin = std::chrono::milliseconds(100);
    MixPool pool(options);
    REQUIRE(kj::test::warm_mix_helpers(pool));
    const auto baseline = pool.stats();
    StressProbe probe(node_count);
    std::atomic<long> progress{-1};
    std::atomic<bool> finished{false};
    std::thread watchdog([&] {
        auto last = -1L;
        auto last_change = std::chrono::steady_clock::now();
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (finished.load(std::memory_order_acquire)) return;
            const auto current = progress.load(std::memory_order_acquire);
            if (current != last) {
                last = current;
                last_change = std::chrono::steady_clock::now();
            } else if (std::chrono::steady_clock::now() - last_change > std::chrono::seconds(5)) {
                std::fprintf(stderr, "Scheduler stress watchdog: no progress at job %ld\n", current);
                std::fflush(stderr);
                std::_Exit(2);
            }
        }
    });

    // Deadlines sweep from almost immediate through the previous job's duration to well past it,
    // so helpers meet deadlines before the job starts, in the middle of a block and at its end.
    constexpr std::array<double, 10> fractions{0.001, 0.05, 0.15, 0.3, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0};
    constexpr long max_jobs = 10000;
    auto previous = std::chrono::microseconds(10);
    long jobs = 0, bad_job = -1;
    int bad_twice = 0, bad_never = 0;
    for (long job = 0; job < max_jobs; ++job) {
        for (auto& run : probe.runs) run.store(0, std::memory_order_relaxed);
        const auto started = std::chrono::steady_clock::now();
        const auto deadline = job % 31 == 30
            ? started - std::chrono::nanoseconds(1)
            : started + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                            previous * fractions[static_cast<std::size_t>(job) % fractions.size()]);
        progress.store(job, std::memory_order_release);
        if (!pool.run(graph, active, &probe, stress_node, deadline)) {
            bad_job = job;
            break;
        }
        int twice = 0, never = 0;
        for (const auto& run : probe.runs) {
            const auto count = run.load(std::memory_order_relaxed);
            twice += count > 1;
            never += count == 0;
        }
        if (twice || never) {
            bad_job = job;
            bad_twice = twice;
            bad_never = never;
            break;
        }
        previous = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started);
        ++jobs;
    }
    finished.store(true, std::memory_order_release);
    watchdog.join();
    REQUIRE(bad_job < 0);
    if (bad_job >= 0) FAIL("job " << bad_job << " ran twice=" << bad_twice << " never=" << bad_never);
    CHECK(jobs == max_jobs);
    const auto stats = pool.stats();
    CHECK(stats.scheduledBlocks - baseline.scheduledBlocks == static_cast<std::uint64_t>(jobs));
    CHECK(stats.deadlineFallbacks > baseline.deadlineFallbacks);
    CHECK(stats.helperNodes > baseline.helperNodes);
}

TEST_CASE("Two pools and a status reader never block the audio callbacks on a shared lock",
          "[unit][audio][scheduler]") {
    MixExecution graph;
    graph.nodes.resize(4);
    for (std::uint32_t i = 0; i < 4; ++i) {
        graph.nodes[i].kind = MixNodeKind::track;
        graph.nodes[i].index = i;
    }
    const std::vector<std::uint8_t> active(4, 1);
    MixPoolOptions options;
    options.workers = 4;
    options.active_spin = std::chrono::microseconds(250);
    MixPool first(options), second(options);
    std::atomic<int> entered{0};
    std::atomic<bool> timed_out{false};
    struct Context {
        std::atomic<int>* entered;
        std::atomic<bool>* timed_out;
        int id;
        std::vector<std::atomic<int>>* runs;
    };
    std::vector<std::atomic<int>> first_runs(4), second_runs(4);
    for (auto* runs : {&first_runs, &second_runs})
        for (auto& run : *runs) run.store(0);
    Context a{&entered, &timed_out, 1, &first_runs}, b{&entered, &timed_out, 2, &second_runs};
    const auto node = [](void* raw, unsigned, std::uint32_t index) noexcept {
        auto& self = *static_cast<Context*>(raw);
        self.entered->fetch_or(self.id, std::memory_order_release);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while ((self.entered->load(std::memory_order_acquire) & 3) != 3 &&
               std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
        if ((self.entered->load(std::memory_order_acquire) & 3) != 3)
            self.timed_out->store(true, std::memory_order_relaxed);
        (*self.runs)[index].fetch_add(1, std::memory_order_relaxed);
    };
    std::thread left([&] { REQUIRE(first.run(graph, active, &a, node)); });
    std::thread right([&] { REQUIRE(second.run(graph, active, &b, node)); });
    std::uint64_t reads = 0;
    while (left.joinable() || right.joinable()) {
        (void)first.stats();
        ++reads;
        if (reads > 100'000) break;
        std::this_thread::yield();
    }
    left.join();
    right.join();
    CHECK_FALSE(timed_out.load());
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(first_runs[i].load() == 1);
        CHECK(second_runs[i].load() == 1);
    }
    CHECK(first.stats().scheduledBlocks == 1);
    CHECK(second.stats().scheduledBlocks == 1);
}

struct ScheduledSide {
    PlaybackPlan plan;
    MixPlan mix;
    std::unique_ptr<MixScratch> scratch = std::make_unique<MixScratch>();
    std::vector<StereoBlock> outputs{}, sources{};
    std::vector<StereoLevel> peaks{};
    std::unique_ptr<MixPool> pool{};
};

ScheduledSide prepare_scheduled(const Project& project, bool offline, unsigned rate, unsigned workers,
                                std::optional<Tick> until = {}) {
    std::unique_ptr<MixPool> pool;
    if (workers > 0) {
        MixPoolOptions options;
        options.workers = workers;
        options.active_spin = std::chrono::milliseconds(100);
        pool = std::make_unique<MixPool>(options);
    }
    ScheduledSide side{prepare_playback(project, rate, make_application_devices(), {}, offline, nullptr, {}, until), {}};
    side.mix = prepare_mix(project, side.plan, true);
    prepare_mix_workers(side.mix, workers ? workers : 1);
    side.outputs.resize(side.plan.tracks.size() + side.mix.groups.size() + 1);
    side.sources.resize(side.outputs.size());
    side.peaks.resize(side.outputs.size());
    side.pool = std::move(pool);
    return side;
}

struct ReferenceSide {
    PlaybackPlan plan;
    MixPlan mix;
    std::unique_ptr<MixScratch> scratch = std::make_unique<MixScratch>();
    std::vector<StereoBlock> outputs{}, sources{};
    std::vector<StereoLevel> peaks{};
};

ReferenceSide prepare_reference(const Project& project, bool offline, unsigned rate, std::optional<Tick> until = {}) {
    ReferenceSide side{prepare_playback(project, rate, make_application_devices(), {}, offline, nullptr, {}, until), {}};
    side.mix = prepare_mix(project, side.plan, true);
    side.outputs.resize(side.plan.tracks.size() + side.mix.groups.size() + 1);
    side.sources.resize(side.outputs.size());
    side.peaks.resize(side.outputs.size());
    return side;
}

std::uint32_t bits(float value) noexcept { return std::bit_cast<std::uint32_t>(value); }

} // namespace

TEST_CASE("Scheduled mix matches the serial reference on a fixture", "[unit][audio][scheduler]") {
    const auto file = fs::path(KJ_FIXTURES_DIR) / "copper-coast.kj";
    const auto project = load_project(file);
    for (const unsigned workers : {1u, 2u, 4u}) {
        auto scheduled = prepare_scheduled(project, true, 8'000, workers, Tick{3840});
        auto reference = prepare_reference(project, true, 8'000, Tick{3840});
        const auto end = scheduled.plan.frames + scheduled.mix.latency;
        for (auto frame = std::uint64_t{0}; frame < end;) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(64, end - frame));
            std::array<float, playback_block> a{}, b{}, c{}, d{};
            std::ranges::fill(scheduled.peaks, StereoLevel{});
            std::ranges::fill(reference.peaks, StereoLevel{});
            scheduled.scratch->outputs = scheduled.outputs;
            scheduled.scratch->sources = scheduled.sources;
            reference.scratch->outputs = reference.outputs;
            reference.scratch->sources = reference.sources;
            const bool va = mix_stereo(scheduled.plan, scheduled.mix, frame, std::span(a).first(count),
                std::span(b).first(count), *scheduled.scratch, scheduled.peaks, {}, nullptr,
                scheduled.pool.get());
            const bool vr = mix_stereo_reference(reference.plan, reference.mix, frame, std::span(c).first(count),
                std::span(d).first(count), *reference.scratch, reference.peaks);
            REQUIRE(va == vr);
            CHECK(std::memcmp(a.data(), c.data(), count * sizeof(float)) == 0);
            CHECK(std::memcmp(b.data(), d.data(), count * sizeof(float)) == 0);
            for (std::size_t i = 0; i < scheduled.peaks.size(); ++i) {
                CHECK(bits(scheduled.peaks[i].left) == bits(reference.peaks[i].left));
                CHECK(bits(scheduled.peaks[i].right) == bits(reference.peaks[i].right));
            }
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
            frame += count;
        }
    }
}

namespace {

bool compare_scheduled_to_reference(const Project& project, bool offline, std::size_t block,
                                    unsigned workers, MixPool& pool, std::optional<Tick> until = {},
                                    unsigned rate = 8'000, std::span<const double> deadline_fractions = {}) {
    const auto devices = kj::test::catalog();
    auto scheduled_plan = prepare_playback(project, rate, devices, {}, offline, nullptr, {}, until);
    auto scheduled_mix = prepare_mix(project, scheduled_plan, true);
    prepare_mix_workers(scheduled_mix, workers);
    auto reference_plan = prepare_playback(project, rate, devices, {}, offline, nullptr, {}, until);
    auto reference_mix = prepare_mix(project, reference_plan, true);
    const auto outputs = scheduled_plan.tracks.size() + scheduled_mix.groups.size() + 1;
    std::vector<StereoBlock> scheduled_outputs(outputs), scheduled_sources(outputs);
    std::vector<StereoBlock> reference_outputs(outputs), reference_sources(outputs);
    std::vector<StereoLevel> scheduled_peaks(outputs), reference_peaks(outputs);
    auto scheduled_scratch = std::make_unique<MixScratch>();
    auto reference_scratch = std::make_unique<MixScratch>();
    scheduled_scratch->outputs = scheduled_outputs;
    scheduled_scratch->sources = scheduled_sources;
    reference_scratch->outputs = reference_outputs;
    reference_scratch->sources = reference_sources;
    const auto end = scheduled_plan.frames + scheduled_mix.latency;
    if (end != reference_plan.frames + reference_mix.latency) return false;
    auto previous_block = std::chrono::microseconds(100);
    std::size_t block_index = 0;
    for (auto frame = std::uint64_t{0}; frame < end; ++block_index) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(block, end - frame));
        std::array<float, playback_block> al{}, ar{}, bl{}, br{};
        std::ranges::fill(scheduled_peaks, StereoLevel{});
        std::ranges::fill(reference_peaks, StereoLevel{});
        scheduled_scratch->outputs = scheduled_outputs;
        scheduled_scratch->sources = scheduled_sources;
        reference_scratch->outputs = reference_outputs;
        reference_scratch->sources = reference_sources;
        if (!deadline_fractions.empty()) {
            const auto fraction = deadline_fractions[block_index % deadline_fractions.size()];
            if (fraction < 0.0)
                scheduled_scratch->deadline = std::chrono::steady_clock::now() - std::chrono::nanoseconds(1);
            else
                scheduled_scratch->deadline = std::chrono::steady_clock::now() +
                    std::chrono::duration_cast<std::chrono::steady_clock::duration>(previous_block * fraction);
        } else {
            scheduled_scratch->deadline = {};
        }
        const auto started = std::chrono::steady_clock::now();
        const bool valid_scheduled = mix_stereo(scheduled_plan, scheduled_mix, frame, std::span(al).first(count),
            std::span(ar).first(count), *scheduled_scratch, scheduled_peaks, {}, nullptr, &pool);
        const bool valid_reference = mix_stereo_reference(reference_plan, reference_mix, frame,
            std::span(bl).first(count), std::span(br).first(count), *reference_scratch, reference_peaks);
        if (!deadline_fractions.empty())
            previous_block = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started);
        if (valid_scheduled != valid_reference) return false;
        if (std::memcmp(al.data(), bl.data(), count * sizeof(float)) != 0) return false;
        if (std::memcmp(ar.data(), br.data(), count * sizeof(float)) != 0) return false;
        for (std::size_t i = 0; i < scheduled_peaks.size(); ++i)
            if (bits(scheduled_peaks[i].left) != bits(reference_peaks[i].left) ||
                bits(scheduled_peaks[i].right) != bits(reference_peaks[i].right)) return false;
        for (std::size_t i = 0; i < outputs; ++i) {
            for (std::size_t j = 0; j < playback_block; ++j)
                if (bits(scheduled_outputs[i].left[j]) != bits(reference_outputs[i].left[j]) ||
                    bits(scheduled_outputs[i].right[j]) != bits(reference_outputs[i].right[j]) ||
                    bits(scheduled_sources[i].left[j]) != bits(reference_sources[i].left[j]) ||
                    bits(scheduled_sources[i].right[j]) != bits(reference_sources[i].right[j]))
                    return false;
        }
        frame += count;
    }
    return true;
}

} // namespace

TEST_CASE("Scheduled mix matches the serial reference with 1, 2, 4 and all workers one hundred times",
          "[unit][audio][scheduler]") {
    std::array<std::uint64_t, 10> seeds{};
    for (std::size_t i = 0; i < seeds.size(); ++i) seeds[i] = 0x5eed0000ULL + i * 17;
    std::vector<Project> projects;
    for (const auto seed : seeds) projects.push_back(kj::test::generate_project(seed));
    const auto all = std::max(1u, std::thread::hardware_concurrency());
    const std::array<unsigned, 4> configurations{1u, 2u, 4u, all};
    for (const auto workers : configurations) {
        INFO("workers " << workers);
        MixPoolOptions options;
        options.workers = workers;
        MixPool pool(options);
        std::array<bool, 10> scheduled_projects{};
        std::size_t scheduled_calls = 0;
        const auto before_all = pool.stats();
        for (int repeat = 0; repeat < 100; ++repeat) {
            const auto& project = projects[static_cast<std::size_t>(repeat) % projects.size()];
            const bool offline = (repeat % 2) == 0;
            const auto block = repeat % 25 == 0 ? std::size_t{7} : (repeat % 2 == 0 ? std::size_t{64} : std::size_t{256});
            const auto before = pool.stats();
            INFO("repeat " << repeat << " workers " << workers << " block " << block << " offline " << offline);
            REQUIRE(compare_scheduled_to_reference(project, offline, block, workers, pool, Tick{240}));
            const auto after = pool.stats();
            if (after.scheduledBlocks > before.scheduledBlocks) {
                ++scheduled_calls;
                scheduled_projects[static_cast<std::size_t>(repeat) % projects.size()] = true;
            }
        }
        const auto after_all = pool.stats();
        const auto scheduled_project_count = static_cast<std::size_t>(
            std::ranges::count(scheduled_projects, true));
        std::printf("generated parity workers=%u scheduledProjects=%zu/10 scheduledCalls=%zu/100 "
                    "scheduledBlocks=%llu serialBlocks=%llu helperNodes=%llu\n",
                    workers, scheduled_project_count, scheduled_calls,
                    static_cast<unsigned long long>(after_all.scheduledBlocks - before_all.scheduledBlocks),
                    static_cast<unsigned long long>(after_all.serialBlocks - before_all.serialBlocks),
                    static_cast<unsigned long long>(after_all.helperNodes - before_all.helperNodes));
        CHECK(after_all.scheduledBlocks > before_all.scheduledBlocks);
        if (workers > 1) {
            CHECK(scheduled_project_count > 0);
            CHECK(after_all.helperNodes > before_all.helperNodes);
        }
    }
}

TEST_CASE("Six-track evening-desktop fixture at 48 kHz runs scheduled with helpers and matches bit for bit",
          "[unit][audio][scheduler]") {
    const auto project = load_project(fs::path(KJ_FIXTURES_DIR) / "evening-desktop.kj");
    REQUIRE(project.tracks.size() == 6);
    for (const unsigned workers : {1u, 2u, 4u}) {
        INFO("workers " << workers);
        auto scheduled = prepare_scheduled(project, true, 48'000, workers);
        auto reference = prepare_reference(project, true, 48'000);
        const auto end = scheduled.plan.frames + scheduled.mix.latency;
        REQUIRE(end == reference.plan.frames + reference.mix.latency);
        REQUIRE(kj::test::warm_mix_helpers(*scheduled.pool));
        const auto warm = scheduled.pool->stats();
        // Between tick 3840 and 7680 four of the six tracks carry notes, so the fixture takes
        // the scheduled path. Compare a short window there bit for bit, repeating it if a busy
        // runner has not yet scheduled a helper node.
        const auto from = scheduled.plan.timing.frame(Tick{3840}).value;
        const auto until = std::min(end, from + 4096);
        auto frame = from;
        int passes = 0;
        for (;;) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(64, end - frame));
            std::array<float, playback_block> a{}, b{}, c{}, d{};
            std::ranges::fill(scheduled.peaks, StereoLevel{});
            std::ranges::fill(reference.peaks, StereoLevel{});
            scheduled.scratch->outputs = scheduled.outputs;
            scheduled.scratch->sources = scheduled.sources;
            reference.scratch->outputs = reference.outputs;
            reference.scratch->sources = reference.sources;
            const bool va = mix_stereo(scheduled.plan, scheduled.mix, frame, std::span(a).first(count),
                std::span(b).first(count), *scheduled.scratch, scheduled.peaks, {}, nullptr,
                scheduled.pool.get());
            const bool vr = mix_stereo_reference(reference.plan, reference.mix, frame, std::span(c).first(count),
                std::span(d).first(count), *reference.scratch, reference.peaks);
            REQUIRE(va == vr);
            CHECK(std::memcmp(a.data(), c.data(), count * sizeof(float)) == 0);
            CHECK(std::memcmp(b.data(), d.data(), count * sizeof(float)) == 0);
            for (std::size_t i = 0; i < scheduled.peaks.size(); ++i) {
                CHECK(bits(scheduled.peaks[i].left) == bits(reference.peaks[i].left));
                CHECK(bits(scheduled.peaks[i].right) == bits(reference.peaks[i].right));
            }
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
            frame += count;
            if (frame < until) continue;
            if (workers == 1 || scheduled.pool->stats().helperNodes > warm.helperNodes || ++passes >= 32)
                break;
            frame = from;
            std::this_thread::yield();
        }
        const auto stats = scheduled.pool->stats();
        CHECK(stats.scheduledBlocks > warm.scheduledBlocks);
        if (workers > 1) CHECK(stats.helperNodes > warm.helperNodes);
    }
}

namespace {

Project make_heavy_project(const DeviceCatalog& devices, int tracks, int ticks) {
    kj::test::Ids ids;
    Project project{"Heavy", 120'000, 1, {}};
    MidiSource source;
    source.id = SourceId{1};
    source.name = "Loop";
    source.length = Tick{ticks};
    for (int pitch = 0; pitch < 4; ++pitch) {
        Note note;
        note.id = NoteId{ids.get()};
        note.data = {Tick{0}, Tick{ticks}, 48u + static_cast<unsigned>(pitch * 5), 100};
        source.notes.push_back(note);
    }
    project.sources.push_back(std::move(source));
    project.next_source_id = 2;
    for (int i = 0; i < tracks; ++i) {
        Track track;
        track.id = TrackId{ids.get()};
        track.name = "Track " + std::to_string(i + 1);
        track.instrument = devices.defaults("kj.poly-synth");
        MidiClip clip{ClipId{ids.get()}, "Clip", {0}, Tick{ticks}, {1}};
        track.clips.push_back(clip);
        if (i % 2 == 0) {
            Insert insert;
            insert.id = SlotId{ids.get()};
            insert.type = "kj.drive";
            insert.value = 600;
            track.inserts.push_back(insert);
            Insert filter;
            filter.id = SlotId{ids.get()};
            filter.type = "kj.filter";
            filter.state = devices.effect_defaults("kj.filter");
            track.inserts.push_back(filter);
        }
        project.tracks.push_back(std::move(track));
    }
    project.next_id = ids.next;
    validate(project);
    return project;
}

} // namespace

TEST_CASE("Scheduled mix matches the serial reference on a heavy generated project for all worker counts",
          "[unit][audio][scheduler]") {
    const auto& devices = kj::test::catalog();
    const auto project = make_heavy_project(devices, 4, 480);
    const auto all = std::max(1u, std::thread::hardware_concurrency());
    for (const unsigned workers : {1u, 2u, 4u, all}) {
        MixPoolOptions options;
        options.workers = workers;
        MixPool pool(options);
        for (int repeat = 0; repeat < 20; ++repeat) {
            INFO("workers " << workers << " repeat " << repeat);
            REQUIRE(compare_scheduled_to_reference(project, true, 64, workers, pool));
        }
        const auto stats = pool.stats();
        CHECK(stats.scheduledBlocks > 0);
        if (workers > 1) CHECK(stats.helperNodes > 0);
    }
}

TEST_CASE("Scheduled heavy project stays bit exact with mid-block deadlines at 48 kHz",
          "[unit][audio][scheduler]") {
    const auto& devices = kj::test::catalog();
    const auto project = make_heavy_project(devices, 4, 480);
    MixPoolOptions options;
    options.workers = 4;
    MixPool pool(options);
    // Fractions below one expire in the middle of a block; fractions above one let helpers run.
    const std::array<double, 8> fractions{0.25, 0.5, 0.75, 0.9, 1.25, 1.5, 2.0, -1.0};
    const auto before = pool.stats();
    REQUIRE(compare_scheduled_to_reference(project, true, 64, 4, pool, std::nullopt, 48'000, fractions));
    const auto after = pool.stats();
    CHECK(after.scheduledBlocks > before.scheduledBlocks);
    CHECK(after.helperNodes > before.helperNodes);
    CHECK(after.deadlineFallbacks > before.deadlineFallbacks);
}
TEST_CASE("Mix benchmark table", "[.mix-bench]") {
    const auto& devices = kj::test::catalog();
    const auto all = std::max(1u, std::thread::hardware_concurrency());
    for (const int tracks : {4, 8}) {
        const auto project = make_heavy_project(devices, tracks, 38400);
        for (const unsigned block : {128u, 256u}) {
            for (const unsigned workers : {1u, 2u, 4u, 8u, all}) {
                const auto bench = benchmark_mix(project, RenderConfig{8'000, {}, true}, devices, false, {}, workers, block);
                std::printf("tracks=%d block=%u workers=%u theoretical=%.3f real=%.3f eff=%.3f serial_ms=%.2f wall_ms=%.2f p99_us=%.2f serial_p99_us=%.2f p50_us=%.2f max_us=%.2f workspace=%zu\n",
                    tracks, block, workers, bench.theoretical_speedup, bench.real_speedup, bench.efficiency,
                    static_cast<double>(bench.serial_wall_nanos) / 1e6, static_cast<double>(bench.wall_nanos) / 1e6,
                    static_cast<double>(bench.p99_nanos) / 1e3, static_cast<double>(bench.serial_p99_nanos) / 1e3,
                    static_cast<double>(bench.p50_nanos) / 1e3, static_cast<double>(bench.max_nanos) / 1e3,
                    bench.workspace_bytes);
            }
        }
    }
    const auto fixture = load_project(fs::path(KJ_FIXTURES_DIR) / "copper-coast.kj");
    for (const unsigned workers : {2u, 4u, 8u}) {
        const auto bench = benchmark_mix(fixture, RenderConfig{48'000, {}, true}, make_application_devices(), false, {}, workers, 128);
        std::printf("copper workers=%u theoretical=%.3f real=%.3f serial_ms=%.2f wall_ms=%.2f p99_us=%.2f serial_p99_us=%.2f\n",
            workers, bench.theoretical_speedup, bench.real_speedup,
            static_cast<double>(bench.serial_wall_nanos) / 1e6, static_cast<double>(bench.wall_nanos) / 1e6,
            static_cast<double>(bench.p99_nanos) / 1e3, static_cast<double>(bench.serial_p99_nanos) / 1e3);
    }
}