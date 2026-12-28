// MIX-002 plug-in delay compensation (ADR-031 phase 1) with deterministic fixed-delay processors.
#include <kj/asset_media.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/production_render.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <fstream>
#include <random>

namespace {
using namespace kj;
namespace fs = std::filesystem;

std::atomic<int> delay_clears{};

// Delays both channels by a fixed number of frames and reports exactly that latency.
class FixedDelay final : public RetainedProcessor {
public:
    explicit FixedDelay(unsigned frames) : left(frames), right(frames) {}
    ProcessorTiming activate() override { return {static_cast<unsigned>(left.size()), 0}; }
    void reset() noexcept override {}
    void clear() override {
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
        ++delay_clears;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        if (left.empty()) return;
        for (std::size_t i = 0; i < l.size(); ++i) {
            std::swap(l[i], left[position]);
            std::swap(r[i], right[position]);
            position = (position + 1) % left.size();
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    std::vector<float> left, right;
    std::size_t position{};
};

std::shared_ptr<const InstrumentProvider> delay_effect(std::string_view id, unsigned frames) {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = id;
    provider->name = "Fixed delay";
    provider->schema = 1;
    provider->create_processor = [frames](const DeviceState&, ProcessorSetup) { return std::make_unique<FixedDelay>(frames); };
    return provider;
}

// Mono PCM16 at 8 kHz with single-sample impulses.
std::shared_ptr<const AudioAssetContent> impulses(std::uint32_t frames, std::initializer_list<std::uint32_t> at) {
    const auto path = fs::current_path() / ("compensation-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R','I','F','F'};
    const auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
    const auto u16 = [&](std::uint16_t v) { bytes.push_back(static_cast<std::uint8_t>(v)); bytes.push_back(static_cast<std::uint8_t>(v >> 8)); };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n)
        u16(std::ranges::find(at, n) != at.end() ? std::uint16_t{16384} : std::uint16_t{0});
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    fs::remove(path, ignored);
    return content;
}

DeviceCatalog delays() {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    for (const auto& [id, frames] : {std::pair{"test.d5", 5u}, {"test.d7", 7u}, {"test.d19", 19u}, {"test.d31", 31u},
                                     {"test.d300", 300u}, {"test.d40000", 40'000u}})
        catalog.admit_effect(delay_effect(id, frames));
    return catalog;
}

// Two tracks play the same impulse region. Track A carries the given insert, track B none.
struct Pair {
    std::shared_ptr<const Project> project;
    Revision revision;
    TrackId a, b;
};

Pair pair(Session& session, std::string_view insert, std::initializer_list<std::uint32_t> at = {10}) {
    auto state = session.commit(0, std::array<Command, 3>{AdmitAudioAsset{"Hit", impulses(400, at)},
                                                          AddTrack{"A"}, AddTrack{"B"}}).state;
    const auto a = state.project->tracks[0].id, b = state.project->tracks[1].id;
    state = session.commit(state.revision, std::array<Command, 3>{SetTrackAudio{a, {1}, {0}}, SetTrackAudio{b, {1}, {0}},
                                                                  AddInsert{a.value, std::string(insert), 0}}).state;
    return {state.project, state.revision, a, b};
}

std::vector<float> render_left(const Project& project, const DeviceCatalog& catalog, std::size_t block,
                               std::optional<TickRange> range = {}) {
    RenderConfig config{8000, range, true};
    const auto render = prepare_production_render(project, config, catalog, true, {});
    std::vector<float> left;
    process_production_render(render, block, {}, [&](std::span<const std::int16_t> pcm) {
        for (std::size_t i = 0; i < pcm.size(); i += 2) left.push_back(pcm[i] / 32767.0f);
    });
    return left;
}

TEST_CASE("Compensation delays every mix edge to the slowest path", "[unit][audio][compensation]") {
    const auto catalog = delays();
    Session session(Project{"Paths", 120'000, 1, {}}, catalog);
    const auto [project, revision, a, b] = pair(session, "test.d19");
    auto state = session.commit(revision, std::array<Command, 1>{AddGroup{"Bus"}}).state;
    const auto group = state.project->groups[0].id;
    // ADR-031 example: 19 frames on A, sent to a group also fed by 31 frames on B,
    // a 7-frame group chain and a 5-frame master chain.
    state = session.commit(state.revision, std::array<Command, 5>{
        AddInsert{b.value, "test.d31", 0}, SetOutput{b, group},
        SetSend{a, group, 0}, AddInsert{group.value, "test.d7", 0}, AddInsert{0, "test.d5", 0}}).state;
    const auto plan = prepare_playback(*state.project, 8000, catalog);
    const auto mix = prepare_mix(*state.project, plan, true);
    REQUIRE(mix.routes.size() == 2);
    CHECK(mix.routes[0].chain_latency == 19);
    CHECK(mix.routes[0].sends[0].delay == 12);
    CHECK(mix.routes[0].output_delay == 19);
    CHECK(mix.routes[1].output_delay == 0);
    CHECK(mix.groups[0].input_latency == 31);
    CHECK(mix.groups[0].output_delay == 0);
    CHECK(mix.master_input_latency == 38);
    CHECK(mix.latency == 43);
    CHECK(mix.compensated_channels == std::vector<std::uint16_t>{0});
    REQUIRE(mix.compensation);
    CHECK(mix.compensation->lines.size() == 2 + 4); // Two edges, and the dry side of each chain (ADR-104).
    CHECK(same_compensation(mix, prepare_mix(*state.project, plan, true)));

    // Bypass adds zero: without inserts there is no delay work at all.
    auto bypassed = *state.project;
    for (auto& slot : bypassed.tracks[0].inserts) slot.bypass = true;
    for (auto& slot : bypassed.tracks[1].inserts) slot.bypass = true;
    for (auto& slot : bypassed.groups[0].inserts) slot.bypass = true;
    for (auto& slot : bypassed.master_inserts) slot.bypass = true;
    const auto dry = prepare_playback(bypassed, 8000, catalog);
    const auto none = prepare_mix(bypassed, dry, true);
    CHECK(none.latency == 0);
    CHECK_FALSE(none.compensation);
    CHECK(none.compensated_channels.empty());
    CHECK_FALSE(same_compensation(mix, none));
}

TEST_CASE("Compensated impulses stay aligned across block sizes and ranges", "[unit][audio][compensation]") {
    const auto catalog = delays();
    Session session(Project{"Null", 120'000, 1, {}}, catalog);
    const auto [project, revision, a, b] = pair(session, "test.d19");
    const auto plan = prepare_playback(*project, 8000, catalog);
    const auto mix = prepare_mix(*project, plan, true);
    REQUIRE(mix.latency == 19);

    // Both impulses land on their arranged frame together, never 19 frames apart.
    std::vector<float> reference;
    for (const std::size_t block : {std::size_t{1}, std::size_t{7}, std::size_t{64}, playback_block}) {
        const auto left = render_left(*project, catalog, block);
        REQUIRE(left.size() == plan.frames);
        const auto peak = std::ranges::max_element(left, {}, [](float v) { return std::abs(v); }) - left.begin();
        CHECK(peak == 10);
        CHECK(std::abs(left[29]) < 1e-6f);
        if (reference.empty()) reference = left;
        else CHECK(left == reference);
    }

    // The aligned sum is exactly twice the uncompensated dry track alone.
    auto one = *project;
    one.tracks[0].regions.clear();
    const auto alone = render_left(one, catalog, playback_block);
    CHECK(std::abs(alone[10]) > 0.1f);
    CHECK(std::abs(reference[10] - 2 * alone[10]) < 1e-4f);

    // A range [A, B) emits exactly B - A frames aligned to the arrangement, including the last sample.
    const TempoIndex timing{project->tempos, 8000};
    const auto start = timing.tick({8}), end = timing.tick({40});
    const auto start_frame = timing.frame(start).value, end_frame = timing.frame(end).value;
    const auto ranged = render_left(*project, catalog, 7, TickRange{start, end});
    REQUIRE(ranged.size() == end_frame - start_frame);
    CHECK(ranged == std::vector<float>(reference.begin() + static_cast<std::ptrdiff_t>(start_frame),
                                       reference.begin() + static_cast<std::ptrdiff_t>(end_frame)));
}

TEST_CASE("Sends and groups null against their uncompensated sum", "[unit][audio][compensation]") {
    const auto catalog = delays();
    Session session(Project{"Groups", 120'000, 1, {}}, catalog);
    auto [project, revision, a, b] = pair(session, "test.d31");
    auto state = session.commit(revision, std::array<Command, 1>{AddGroup{"Bus"}}).state;
    const auto group = state.project->groups[0].id;
    // A (31 frames) goes direct and sends silently to a 7-frame group fed by B.
    state = session.commit(state.revision, std::array<Command, 3>{SetOutput{b, group}, SetSend{a, group, silent_gain},
                                                                  AddInsert{group.value, "test.d7", 0}}).state;
    const auto plan = prepare_playback(*state.project, 8000, catalog);
    const auto mix = prepare_mix(*state.project, plan, true);
    CHECK(mix.latency == 38);
    CHECK(mix.routes[0].output_delay == 7);
    CHECK(mix.routes[0].sends[0].delay == 0);
    CHECK(mix.routes[1].output_delay == 31);
    CHECK(mix.groups[0].output_delay == 0);
    const auto left = render_left(*state.project, catalog, 13);
    const auto peak = std::ranges::max_element(left, {}, [](float v) { return std::abs(v); }) - left.begin();
    CHECK(peak == 10);
    for (std::size_t i = 0; i < left.size(); ++i)
        if (i != 10) CHECK(std::abs(left[i]) < 1e-6f);
}

TEST_CASE("Delay lines reset in constant time and never replay history", "[unit][audio][compensation]") {
    DelayLine line{3, std::vector<float>(3), std::vector<float>(3)};
    std::array<float, 4> l{1, 2, 3, 4}, r{5, 6, 7, 8};
    line.process(l, r);
    CHECK(l == std::array<float, 4>{0, 0, 0, 1});
    CHECK(r == std::array<float, 4>{0, 0, 0, 5});
    line.reset();
    std::array<float, 4> silence{}, other{};
    line.process(silence, other);
    CHECK(silence == std::array<float, 4>{});
    CHECK(other == std::array<float, 4>{});
}

TEST_CASE("Compensation rejects latency above its bounds", "[unit][audio][compensation][limit]") {
    const auto catalog = delays();
    Session session(Project{"Limit", 120'000, 1, {}}, catalog);
    auto [project, revision, a, b] = pair(session, "test.d40000");
    auto state = session.commit(revision, std::array<Command, 1>{AddInsert{a.value, "test.d40000", 0}}).state;
    const auto plan = prepare_playback(*state.project, 8000, catalog);
    try {
        (void) prepare_mix(*state.project, plan, true);
        FAIL("80000 frames of latency must be rejected");
    } catch (const Error& error) { CHECK(error.code == ErrorCode::limit); }
}

TEST_CASE("Offline renders start from fresh history without owner clears", "[unit][audio][compensation]") {
    const auto catalog = delays();
    Session session(Project{"Fresh", 120'000, 1, {}}, catalog);
    const auto [project, revision, a, b] = pair(session, "test.d300", {10, 390});
    delay_clears = 0;
    const auto first = render_left(*project, catalog, playback_block);
    const auto second = render_left(*project, catalog, playback_block);
    CHECK(first == second);
    CHECK(first.size() == 400 + 0);
    CHECK(delay_clears == 0);
}

} // namespace

namespace {
using namespace kj;

// Fixed latency zero, fixed reported tail.
class Tail final : public RetainedProcessor {
public:
    explicit Tail(std::int64_t frames) : frames(frames) {}
    ProcessorTiming activate() override { return {0, frames}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {}
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
private:
    std::int64_t frames;
};

std::shared_ptr<const InstrumentProvider> tail_effect(std::string_view id, std::int64_t frames) {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = id;
    provider->name = "Tail";
    provider->schema = 1;
    provider->create_processor = [frames](const DeviceState&, ProcessorSetup) { return std::make_unique<Tail>(frames); };
    return provider;
}

TEST_CASE("Effect tails add along serial paths and take the maximum at fan-in", "[unit][audio][compensation]") {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    for (const auto& [id, frames] : {std::pair{"test.t100", std::int64_t{100}}, {"test.t40", std::int64_t{40}},
                                     {"test.t7", std::int64_t{7}}, {"test.unknown", std::int64_t{-1}}})
        catalog.admit_effect(tail_effect(id, frames));
    Session session(Project{"Tails", 120'000, 1, {}}, catalog);
    auto [project, revision, a, b] = pair(session, "test.t100");
    auto state = session.commit(revision, std::array<Command, 1>{AddGroup{"Bus"}}).state;
    const auto group = state.project->groups[0].id;
    // A: 100 then 40 in series, direct. B: no insert, through a 7-frame group. Master: 7.
    state = session.commit(state.revision, std::array<Command, 4>{AddInsert{a.value, "test.t40", 0}, SetOutput{b, group},
        AddInsert{group.value, "test.t7", 0}, AddInsert{0, "test.t7", 0}}).state;
    auto plan = prepare_playback(*state.project, 8000, catalog);
    CHECK(plan.effect_tail == 147);
    CHECK(plan.frames == 400 + 147);
    CHECK_FALSE(plan.effect_tail_truncated);

    // Sending A to the group makes the group path 140 + 7 and the total 154.
    state = session.commit(state.revision, std::array<Command, 1>{SetSend{a, group, 0}}).state;
    plan = prepare_playback(*state.project, 8000, catalog);
    CHECK(plan.effect_tail == 154);

    // An unknown tail consumes the ten-second cap and flags truncation.
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{b.value, "test.unknown", 0}}).state;
    plan = prepare_playback(*state.project, 8000, catalog);
    CHECK(plan.effect_tail == 8000 * playback_effect_tail_seconds);
    CHECK(plan.effect_tail_truncated);
}

// Records the context of every process call and can report a latency change on demand.
std::vector<std::pair<std::uint64_t, std::size_t>> probe_calls;
std::atomic<bool> probe_drifted{};
std::vector<std::chrono::steady_clock::time_point> probe_deadlines;
class Probe final : public RetainedProcessor {
public:
    explicit Probe(ProcessorTiming timing = {}) : timing_(timing) {}
    ProcessorTiming activate() override { return timing_; }
    void reset() noexcept override {}
    void process(ProcessorContext time, std::span<const ProcessorEvent>, std::span<float> l, std::span<float>) noexcept override {
        probe_calls.emplace_back(time.frame, l.size());
        probe_deadlines.push_back(time.deadline);
    }
    bool timing_changed() const noexcept override { return probe_drifted.load(); }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
private:
    ProcessorTiming timing_;
};

DeviceCatalog probes() {
    auto catalog = delays();
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.probe";
    provider->name = "Probe";
    provider->schema = 1;
    provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Probe>(); };
    catalog.admit_effect(provider);
    return catalog;
}

TEST_CASE("Each stage hears the arrangement behind its upstream delay", "[unit][audio][compensation]") {
    const auto catalog = probes();
    Session session(Project{"Context", 120'000, 1, {}}, catalog);
    const auto [project, revision, a, b] = pair(session, "test.d19");
    auto state = session.commit(revision, std::array<Command, 1>{AddGroup{"Bus"}}).state;
    const auto group = state.project->groups[0].id;
    // ADR-031 example with a probe first on the group (upstream 31) and last on the master (upstream 31 + 5).
    state = session.commit(state.revision, std::array<Command, 6>{
        AddInsert{b.value, "test.d31", 0}, SetOutput{b, group}, SetSend{a, group, 0},
        AddInsert{group.value, "test.probe", 0}, AddInsert{0, "test.d5", 0}, AddInsert{0, "test.probe", 0}}).state;
    const auto plan = prepare_playback(*state.project, 8000, catalog);
    const auto mix = prepare_mix(*state.project, plan, true);
    REQUIRE(mix.latency == 36);
    REQUIRE(mix.groups[0].chain.front().upstream == 31);
    REQUIRE(mix.master_chain.back().upstream == 36);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 64> l{}, r{};
    probe_calls.clear();
    CHECK(mix_stereo(plan, mix, 100, l, r, *scratch));
    CHECK(probe_calls == std::vector<std::pair<std::uint64_t, std::size_t>>{{69, 64}, {64, 64}});

    // Before the delayed signal arrives the stage reports position zero, then continues from zero.
    probe_calls.clear();
    CHECK(mix_stereo(plan, mix, 10, l, r, *scratch));
    CHECK(probe_calls == std::vector<std::pair<std::uint64_t, std::size_t>>{{0, 21}, {0, 43}, {0, 26}, {0, 38}});
}

TEST_CASE("Instrument priming, note blocks and inserts share one deadline through restart", "[unit][audio][isolation]") {
    auto catalog = probes();
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.synth";
    provider->name = "Synth";
    provider->schema = 1;
    provider->post_note_seconds = 1;
    provider->create_processor = [](const DeviceState&, ProcessorSetup) {
        return std::make_unique<Probe>(ProcessorTiming{16, 8});
    };
    catalog.admit(provider);
    Session session(Project{"Deadline", 120'000, 4, {{{1}, "Track", {{{2}, "Phrase", {}, {960}, {1}}}}},
        {{{1}, "Notes", {960}, {{{3}, {{0}, {960}, 60, 100}}}}}, 2}, catalog);
    const auto project = session.commit(0, std::array<Command, 2>{
        AssignInstrument{{1}, "test.synth"}, AddInsert{1, "test.probe", 0}}).state.project;
    auto health = std::make_shared<LiveHealth>();
    const std::array bindings{ProcessorBinding{1, {}, "test.synth", health, {16, 8}, 1}};
    auto plan = prepare_playback(*project, 8000, catalog, {}, false, nullptr, bindings);
    REQUIRE(plan.processors.size() == 1);
    auto& lane = *plan.processors.front().lane;
    REQUIRE(lane.monitor == health);
    REQUIRE(plan.frames == plan.processors.front().events.back().frame + 8);
    plan.boundaries.push_back({10, 100000, {4, 4}});
    plan.boundaries.push_back({30, 100000, {3, 4}});
    const auto mix = prepare_mix(*project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    scratch->deadline = std::chrono::steady_clock::now();
    std::array<float, 64> left{}, right{};
    probe_deadlines.clear();
    probe_calls.clear();
    REQUIRE(mix_stereo(plan, mix, 0, left, right, *scratch));
    CHECK(probe_deadlines == std::vector(7u, scratch->deadline));
    CHECK(probe_calls == std::vector<std::pair<std::uint64_t, std::size_t>>{
        {0, 10}, {10, 6}, {16, 14}, {30, 50}, {0, 10}, {10, 20}, {30, 34}});
    health->latch(ProcessorFault::timeout);
    const auto muted = prepare_playback(*project, 8000, catalog, {}, false, nullptr, bindings);
    REQUIRE_FALSE(muted.processors.front().lane->instance);
    CHECK(muted.frames == plan.frames);
    ProcessorLease replacement;
    replacement.acquire(*provider, project->tracks.front().instrument, {8000, 256, 2, false}, nullptr, {});
    REQUIRE(lane.exchange_muted(replacement));
    health->fault = ProcessorFault::none;
    probe_calls.clear();
    REQUIRE(mix_stereo(plan, mix, 64, left, right, *scratch));
    CHECK(probe_calls == std::vector<std::pair<std::uint64_t, std::size_t>>{{64, 16}, {80, 64}, {64, 64}});
}

TEST_CASE("Every serial stage inherits the deadline across delay, tempo and meter splits", "[unit][audio][compensation]") {
    const auto catalog = probes();
    Session session(Project{"Deadline", 120'000, 1, {}}, catalog);
    const auto [project, revision, a, b] = pair(session, "test.d19");
    const auto state = session.commit(revision, std::array<Command, 2>{
        AddInsert{a.value, "test.probe", 0}, AddInsert{0, "test.probe", 0}}).state;
    auto plan = prepare_playback(*state.project, 8000, catalog);
    plan.boundaries.push_back({10, 100000, {4, 4}});
    plan.boundaries.push_back({30, 100000, {3, 4}});
    const auto mix = prepare_mix(*state.project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    scratch->deadline = std::chrono::steady_clock::now();
    std::array<float, 64> left{}, right{};
    probe_deadlines.clear();
    CHECK(mix_stereo(plan, mix, 0, left, right, *scratch));
    CHECK(probe_deadlines == std::vector(8u, scratch->deadline));
}

TEST_CASE("A latency change suppresses the block and aborts renders", "[unit][audio][compensation]") {
    const auto catalog = probes();
    Session session(Project{"Drift", 120'000, 1, {}}, catalog);
    const auto [project, revision, a, b] = pair(session, "test.probe");
    probe_drifted = false;
    const auto plan = prepare_playback(*project, 8000, catalog);
    const auto mix = prepare_mix(*project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 64> l{}, r{};
    CHECK(mix_stereo(plan, mix, 0, l, r, *scratch));
    CHECK(std::ranges::any_of(l, [](float v) { return v != 0; }));
    probe_drifted = true;
    CHECK_FALSE(mix_stereo(plan, mix, 0, l, r, *scratch));
    CHECK(std::ranges::all_of(l, [](float v) { return v == 0; }));
    CHECK(std::ranges::all_of(r, [](float v) { return v == 0; }));
    try {
        render_left(*project, catalog, 64);
        FAIL("A render with a changed latency was published");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::conflict);
    }
    probe_drifted = false;
}

TEST_CASE("Live delay rings share one bounded pool", "[unit][audio][compensation][limit]") {
    const auto catalog = delays();
    Session session(Project{"Pool", 120'000, 1, {}}, catalog);
    const auto [project, revision, a, b] = pair(session, "test.d300");
    const auto plan = prepare_playback(*project, 8000, catalog);
    CompensationPool pool{8192};
    {
        // Track B is delayed by 300 frames, and so is the dry side of the effects of track A (ADR-104): 2 * 300 * 2 channels * 4 bytes.
        const auto mix = prepare_mix(*project, plan, true, &pool);
        CHECK(pool.used() == 4800);
        try {
            (void)prepare_mix(*project, plan, true, &pool);
            FAIL("A second graph exceeded the pool");
        } catch (const Error& error) {
            CHECK(error.code == ErrorCode::limit);
        }
        CHECK(pool.used() == 4800);
    }
    CHECK(pool.used() == 0);
    CHECK(prepare_mix(*project, plan, true).compensation->pool == nullptr);
}

} // namespace
