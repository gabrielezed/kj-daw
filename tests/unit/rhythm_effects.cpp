// #117: the step gate, note-synchronized delay, curved automation and repeated automation ranges.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>
#include <kj/timing.hpp>

#include <cmath>
#include <sstream>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 48'000;

struct Clock final : MusicalClock {
    explicit Clock(std::vector<TempoPoint> points) : index(points, rate) {}
    std::uint64_t frame(Tick at) const noexcept override { return index.frame(at).value; }
    Tick tick(std::uint64_t at) const noexcept override { return index.tick({at}); }
    TempoIndex index;
};

DeviceState state_of(const DeviceCatalog& devices, std::string_view type,
                     std::initializer_list<std::pair<std::string_view, ParameterValue>> changes) {
    auto state = devices.effect_defaults(type);
    for (const auto& [id, value] : changes)
        std::ranges::find(state.parameters, id, &DeviceParameter::id)->value = value;
    return state;
}

// Processes in uneven blocks, as a live host does, or in one size.
std::vector<float> run(const DeviceCatalog& devices, const DeviceState& state, const Clock& clock, std::vector<float> input,
                       std::vector<std::size_t> sizes, std::uint64_t start = 0) {
    auto effect = devices.processor_effect(state.type)->create_processor(state, {rate, 512, 2, true});
    (void)effect->activate();
    auto right = input;
    std::size_t block = 0;
    for (std::size_t done = 0; done < input.size();) {
        const auto count = std::min(sizes[block++ % sizes.size()], input.size() - done);
        const auto frame = start + done;
        const auto tick = clock.tick(frame);
        effect->process({frame, tick, clock.index.tempo_at(tick), 4, 4, false, {}, &clock}, {},
                        std::span(input).subspan(done, count), std::span(right).subspan(done, count));
        done += count;
    }
    CHECK(input == right);
    effect->deactivate();
    return input;
}

const Automation& lane(const Session& session) { return session.snapshot().project->master_automation.front(); }

void gain_lane(Session& session, std::vector<AutomationPoint> points) {
    session.commit(0, std::array<Command, 1>{SetAutomation{0, {}, "gain", std::move(points)}});
}
void repeat(Session& session, std::int64_t start, std::int64_t end, std::uint32_t times) {
    session.commit(session.snapshot().revision, std::array<Command, 1>{RepeatAutomationRange{0, {}, "gain", {start}, {end}, times}});
}
double value_at(const Automation& item, std::int64_t tick) {
    const auto next = std::ranges::upper_bound(item.points, tick, {}, [](const AutomationPoint& p) { return p.at.value; });
    if (next == item.points.begin()) return item.points.front().value;
    const auto& from = *std::prev(next);
    if (next == item.points.end()) return from.value;
    const auto t = double(tick - from.at.value) / double(next->at.value - from.at.value);
    return from.value + automation_progress(from.curve, t) * (next->value - from.value);
}
}

TEST_CASE("#117 the step gate opens and closes on the grid, across a tempo change", "[audio]") {
    const auto devices = make_application_devices();
    // 120 BPM for one bar, then 90 BPM. A sixteenth lasts 6,000 and then 8,000 frames.
    const Clock clock({{{1}, {0}, 120'000}, {{2}, {3840}, 90'000}});
    const auto state = state_of(devices, "kj.step-gate", {{"attack", .1}, {"release", .1}, {"level-2", 50.}, {"level-3", 0.},
                                                          {"length-4", 100.}, {"length-5", 25.}});
    const auto output = run(devices, state, clock, std::vector<float>(200'000, 1.f), {512});
    const auto level = [&](std::size_t frame) { return output[frame]; };
    CHECK(level(2'990) == 1.f); // Step 1 is open for half its length.
    CHECK(level(3'010) == 0.f);
    CHECK(level(5'999) == 0.f);
    CHECK_THAT(level(6'010), WithinAbs(.5, 1e-6));
    CHECK(level(12'100) == 0.f); // Step 3 has no level.
    CHECK(level(23'999) == 1.f); // Step 4 joins step 5, which closes after a quarter.
    CHECK(level(24'000) == 1.f);
    CHECK(level(25'490) == 1.f);
    CHECK(level(25'510) == 0.f);
    // The second bar starts at frame 96,000, where step 1 lasts 8,000 frames.
    CHECK(level(95'999) == 0.f);
    CHECK(level(96'010) == 1.f);
    CHECK(level(99'990) == 1.f);
    CHECK(level(100'010) == 0.f);
    CHECK_THAT(level(104'010), WithinAbs(.5, 1e-6));
    CHECK(run(devices, state, clock, std::vector<float>(200'000, 1.f), {1, 37, 512, 200}) == output);
}

TEST_CASE("#117 the step gate follows a ramp and starts anywhere", "[audio]") {
    const auto devices = make_application_devices();
    const Clock clock({{{1}, {0}, 90'000, true}, {{2}, {7680}, 180'000}});
    const auto state = state_of(devices, "kj.step-gate", {{"attack", .1}, {"release", .1}, {"rate", std::int32_t{4}},
                                                          {"steps", std::int32_t{32}}, {"length-20", 0.}, {"depth", 80.}});
    const auto output = run(devices, state, clock, std::vector<float>(300'000, 1.f), {512});
    for (std::int64_t step = 0; step < 32; ++step) {
        const auto open = clock.frame({step * 160}), close = clock.frame({step * 160 + 80}), next = clock.frame({step * 160 + 160});
        INFO(step);
        CHECK_THAT(output[open + 6], WithinAbs(step == 19 ? .2 : 1., 1e-6));
        CHECK_THAT(output[close - 1], WithinAbs(step == 19 ? .2 : 1., 1e-6));
        CHECK_THAT(output[close + 6], WithinAbs(.2, 1e-6));
        CHECK_THAT(output[next - 1], WithinAbs(.2, 1e-6));
    }
    const auto tail = run(devices, state, clock, std::vector<float>(100'000, 1.f), {512}, 100'000);
    CHECK(std::ranges::equal(std::span(tail).subspan(1'000), std::span(output).subspan(101'000, 99'000)));
}

TEST_CASE("#117 a synchronized delay repeats on the grid", "[audio]") {
    const auto devices = make_application_devices();
    const auto state = state_of(devices, "kj.delay", {{"mix", 100.}, {"feedback", 50.}, {"sync", std::int32_t{6}}});
    const auto peak = [](std::span<const float> output, std::uint64_t around) {
        const auto window = output.subspan(around - 40, 80);
        return static_cast<std::uint64_t>(std::ranges::max_element(window) - window.begin()) + around - 40;
    };
    std::vector<float> input(160'000);
    input[0] = 1;
    // An eighth at 120 BPM is 12,000 frames.
    const auto steady = run(devices, state, Clock({{{1}, {0}, 120'000}}), input, {512});
    CHECK(steady[12'000] == 1.f);
    CHECK(steady[24'000] == .5f);
    CHECK(steady[36'000] == .25f);
    CHECK(run(devices, state, Clock({{{1}, {0}, 120'000}}), input, {1, 37, 512, 200}) == steady);
    // After a change to 80 BPM at the first beat the repeats keep landing on the eighths.
    const Clock clock({{{1}, {0}, 120'000}, {{2}, {960}, 80'000}});
    const auto changed = run(devices, state, clock, input, {512});
    for (std::int64_t repeat = 1; repeat < 6; ++repeat) {
        INFO(repeat);
        const auto expected = clock.frame({repeat * 480});
        const auto found = peak(changed, expected);
        CHECK(found + 2 >= expected);
        CHECK(found <= expected + 2);
        CHECK(changed[found] > 0.f);
    }
    // A half note at 20 BPM lasts six seconds, so it halves twice to fit the two-second line.
    const auto slow = state_of(devices, "kj.delay", {{"mix", 100.}, {"feedback", 0.}, {"sync", std::int32_t{12}}});
    CHECK(run(devices, slow, Clock({{{1}, {0}, 20'000}}), input, {512})[72'000] == 1.f);
}

TEST_CASE("#117 automation curves bend a segment and survive storage", "[audio][persistence]") {
    CHECK(automation_progress(0, .3) == .3);
    for (const auto curve : {-100, -30, 45, 100}) {
        CHECK(automation_progress(curve, 0) == 0);
        CHECK_THAT(automation_progress(curve, 1), WithinAbs(1, 1e-12));
        CHECK((automation_progress(curve, .5) < .5) == (curve > 0));
        CHECK_THAT(automation_progress(curve, .5) + automation_progress(-curve, .5), WithinAbs(1, 1e-12));
    }
    const auto devices = make_application_devices();
    Session session(Project{"Curves", 120'000, 1, {}}, devices);
        gain_lane(session, {{{0}, 0, 60}, {{960}, -600}, {{1920}, 0, -100}, {{3840}, -1200}});
    const auto project = *session.snapshot().project;
    std::stringstream file;
    write_project(file, project);
    CHECK(file.str().find("point 0 0 60\npoint 960 -600\npoint 1920 0 -100\n") != std::string::npos);
    CHECK(read_project(file).master_automation == project.master_automation);

    AutomationCurve curve{{0, 1000}, {0.f, 100.f}, {60, 0}};
    CHECK_THAT(curve.at(500), WithinAbs(100 * automation_progress(60, .5), 1e-3));
    curve.bends.clear();
    CHECK_THAT(curve.at(500), WithinAbs(50, 1e-4));
    Session refused(Project{"Curves", 120'000, 1, {}}, devices);
    CHECK_THROWS_AS(gain_lane(refused, {{{0}, 0, 101}}), Error);
}

TEST_CASE("#117 repeating a range copies its shape", "[contract]") {
    const auto devices = make_application_devices();
    SECTION("a pumping bar that ends where it starts joins without a step") {
        Session session(Project{"Curves", 120'000, 1, {}}, devices);
        gain_lane(session, {{{0}, -1200, 40}, {{960}, 0}, {{3840}, -1200}, {{20'000}, 0}});
        repeat(session, 0, 3840, 3);
        const auto& result = lane(session);
        REQUIRE(result.points.size() == 10);
        for (std::int64_t copy = 0; copy < 4; ++copy) {
            CHECK(result.points[static_cast<std::size_t>(2 * copy)] == AutomationPoint{{copy * 3840}, -1200, 40});
            CHECK(result.points[static_cast<std::size_t>(2 * copy + 1)] == AutomationPoint{{copy * 3840 + 960}, 0});
        }
        CHECK(result.points[8] == AutomationPoint{{4 * 3840}, -1200});
        CHECK(result.points[9] == AutomationPoint{{20'000}, 0});
        session.undo(session.snapshot().revision);
        CHECK(lane(session).points.size() == 4);
    }
    SECTION("a range cut out of longer segments keeps every value") {
        Session session(Project{"Curves", 120'000, 1, {}}, devices);
        gain_lane(session, {{{0}, 0}, {{1000}, -1000, 50}, {{3000}, 1000, -80}, {{9000}, -2000}, {{40'000}, -500}});
        const auto before = lane(session);
        repeat(session, 2000, 4000, 4);
        const auto& result = lane(session);
        for (std::int64_t tick = 0; tick < 2000; tick += 50) CHECK_THAT(value_at(result, tick), WithinAbs(value_at(before, tick), 12));
        for (std::int64_t copy = 0; copy < 5; ++copy)
            for (std::int64_t tick = 2000; tick < 4000; tick += 50) {
                INFO(copy << ' ' << tick);
                CHECK_THAT(value_at(result, tick + copy * 2000), WithinAbs(value_at(before, tick), 12));
            }
        for (std::int64_t tick = 12'000; tick < 45'000; tick += 500)
            CHECK_THAT(value_at(result, tick), WithinAbs(value_at(before, tick), 2));
    }
    SECTION("refusals") {
        Session session(Project{"Curves", 120'000, 1, {}}, devices);
        gain_lane(session, {{{0}, 0}, {{960}, -600}});
        CHECK_THROWS_AS(repeat(session, 960, 960, 1), Error);
        CHECK_THROWS_AS(repeat(session, 0, 960, 0), Error);
        CHECK_THROWS_AS(repeat(session, 0, 960, 65'536), Error);
        CHECK_THROWS_AS(session.commit(1, std::array<Command, 1>{RepeatAutomationRange{0, {}, "pan", {0}, {960}, 1}}), Error);
    }
}

TEST_CASE("#117 a cut through a frequency sweep falls on the sweep", "[contract]") {
    const auto devices = make_application_devices();
    Session session(Project{"Sweep", 120'000, 1, {}}, devices);
    session.commit(0, std::array<Command, 1>{AddInsert{0, "kj.filter", 0}});
    const auto slot = session.snapshot().project->master_inserts.front().id;
    session.commit(1, std::array<Command, 1>{SetAutomation{0, slot, "frequency", {{{0}, 100'000}, {{2000}, 10'000'000}}}});
    session.commit(2, std::array<Command, 1>{RepeatAutomationRange{0, slot, "frequency", {1000}, {2000}, 1}});
    // Halfway between 100 Hz and 10 kHz by ratio is 1 kHz.
    const auto& points = lane(session).points;
    REQUIRE(points.size() == 5);
    CHECK(points[1] == AutomationPoint{{1000}, 1'000'000});
    CHECK(points[3] == AutomationPoint{{2000}, 1'000'000});
}

TEST_CASE("#117 records carry curves and repeats, and combination keeps them", "[contract]") {
    const auto devices = make_application_devices();
    const auto edited = [&](const Project& project, const std::string& records) {
        std::istringstream input("KJ-EDIT 1\n" + records);
        Session session(project, devices);
        return *session.commit(0, read_batch(input)).state.project;
    };
    const auto base = edited(Project{"Curves", 120'000, 1, {}}, "tracks.add \"Lead\"\nautomation.set 1 0 \"gain\" 0:0,960:-600\n");
    const auto theirs = edited(base, "automation.add-points 1 0 \"gain\" 0:-12db~-60\nautomation.repeat-range 1 0 \"gain\" 0 960 2\n");
    const auto& points = theirs.tracks.front().automation.front().points;
    CHECK(points.front() == AutomationPoint{{0}, -1200, -60});
    CHECK(points.back().at.value == 3 * 960 - 1);
    const auto ours = edited(base, "tracks.set-pan 1 200\n");
    const auto plan = combine_projects(base, ours, theirs, {}, devices);
    REQUIRE(plan.conflicts.empty());
    REQUIRE(plan.unsupported.empty());
    std::string records;
    for (const auto& step : plan.steps) records += step.record + '\n';
    CHECK(edited(ours, records).tracks.front().automation == theirs.tracks.front().automation);
    for (const auto* bad : {"0:0~", "0:0~x", "0:0~101", "0:0~1~2"})
        CHECK_THROWS_AS(edited(base, std::string("automation.set 1 0 \"gain\" ") + bad + "\n"), Error);
}
