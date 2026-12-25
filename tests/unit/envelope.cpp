// MIX-009 (#209, ADR-087): the Envelope effect alone.
#include <kj/composition.hpp>
#include <kj/timing.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <random>

using namespace kj;
using Catch::Matchers::WithinAbs;

void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
constexpr unsigned rate = 48'000;
constexpr double ms = rate / 1000.;
enum Trigger : std::int32_t { by_notes, by_level, by_hits, by_tempo };
using Signal = std::vector<float>;
using Changes = std::initializer_list<std::pair<std::string_view, ParameterValue>>;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
const InstrumentProvider& provider() { return *devices().processor_effect("kj.envelope"); }
DeviceState settings(Changes changes) {
    auto state = devices().effect_defaults("kj.envelope");
    for (const auto& [id, value] : changes) {
        const auto found = std::ranges::find(state.parameters, id, &DeviceParameter::id);
        REQUIRE(found != state.parameters.end());
        found->value = value;
    }
    return state;
}
// Straight lines are easy to predict.
DeviceState straight(Changes changes) {
    auto state = settings(changes);
    for (const auto* id : {"attack-curve", "decay-curve", "release-curve"}) std::ranges::find(state.parameters, id, &DeviceParameter::id)->value = 0.;
    return state;
}

struct Clock final : MusicalClock {
    explicit Clock(std::vector<TempoPoint> points = {{{1}, {0}, 120'000}}) : index(points, rate) {}
    std::uint64_t frame(Tick at) const noexcept override { return index.frame(at).value; }
    Tick tick(std::uint64_t at) const noexcept override { return index.tick({at}); }
    TempoIndex index;
};
struct Note { std::uint64_t start, end; unsigned pitch{60}, velocity{100}; };
struct Change { std::uint64_t at; std::string_view id; ParameterValue value; };
struct Setup {
    std::size_t block{256};
    std::uint64_t start{};
    std::vector<Note> notes{};
    Signal key{};
    std::vector<Change> changes{};
    Clock clock{};
    bool history{}; // Also tells the device what happened before `start`.
};
struct Result {
    std::unique_ptr<RetainedProcessor> effect;
    Signal left, right;
    unsigned latency{};
};
Result run(const DeviceState& state, Signal input, const Setup& setup = {}) {
    Result result{provider().create_processor(state, {rate, 512, 2, true}), input, input, 0};
    result.latency = result.effect->activate().latency;
    result.effect->reset();
    struct At { std::uint64_t frame; ProcessorEvent event; };
    std::vector<At> list;
    std::uint64_t token{};
    for (const auto& note : setup.notes) {
        list.push_back({note.start, {0, note.pitch, note.velocity, ++token, true}});
        list.push_back({note.end, {0, note.pitch, 0, token, false}});
    }
    std::ranges::stable_sort(list, {}, [](const At& item) { return std::pair(item.frame, item.event.on); });
    for (std::size_t done = 0; done < input.size();) {
        const auto frame = setup.start + done;
        for (const auto& change : setup.changes)
            if (change.at == done) CHECK(result.effect->deliver(change.id, change.value));
        auto count = std::min(setup.block, input.size() - done);
        for (const auto& change : setup.changes) if (change.at > done) count = std::min<std::size_t>(count, change.at - done);
        std::vector<ProcessorEvent> events;
        const bool history = setup.history && done == 0;
        for (auto item : list) {
            if (item.frame < frame && history) {
                item.event.age = frame - item.frame;
                events.push_back(item.event);
            } else if (item.frame >= frame && item.frame < frame + count) {
                item.event.offset = static_cast<unsigned>(item.frame - frame);
                events.push_back(item.event);
            }
        }
        const auto tick = setup.clock.tick(frame);
        const std::span<const float> key(setup.key);
        ProcessorContext context{frame, tick, setup.clock.index.tempo_at(tick), 4, 4, false, {}, &setup.clock};
        if (!key.empty()) context.key_left = context.key_right = key.subspan(done, count);
        context.history = history;
        result.effect->process(context, events, std::span(result.left).subspan(done, count), std::span(result.right).subspan(done, count));
        done += count;
    }
    return result;
}
std::size_t at(double milliseconds) { return static_cast<std::size_t>(std::lround(milliseconds * ms)); }
double largest_step(std::span<const float> signal) {
    double most = 0;
    for (std::size_t i = 1; i < signal.size(); ++i) most = std::max<double>(most, std::abs(signal[i] - signal[i - 1]));
    return most;
}
// Frames where a one shot with an instant attack starts.
std::vector<std::size_t> starts(std::span<const float> output) {
    std::vector<std::size_t> found;
    for (std::size_t i = 1; i < output.size(); ++i)
        if (output[i] > output[i - 1] + .02f && (found.empty() || i - found.back() > 480)) found.push_back(i);
    return found;
}
Signal steady(std::size_t frames, float level = 1) { return Signal(frames, level); }

DeviceState edited(const DeviceState& state, std::string_view operation, std::vector<DeviceParameter> arguments) {
    const auto& declared = provider_operation(provider(), operation);
    return run_mutation(provider(), declared, {state, {}, arguments});
}
double answer(const DeviceState& state, std::string_view operation, std::vector<DeviceParameter> arguments, std::string_view result) {
    const auto& declared = provider_operation(provider(), operation);
    for (const auto& item : run_query(provider(), declared, {state, {}, arguments}))
        if (item.id == result) return std::visit([](auto value) { return static_cast<double>(value); }, item.value);
    FAIL("No such result");
    return 0;
}
}

TEST_CASE("Envelope stages last their time and follow their curves", "[audio][envelope]") {
    const auto state = straight({{"attack", 100.}, {"hold", 50.}, {"decay", 200.}, {"sustain", 40.}, {"release", 100.}});
    const auto output = run(state, steady(at(1000)), {.notes = {{at(100), at(600)}}}).left;
    const std::pair<double, double> expected[]{{50, 0}, {150, .5}, {200, 1}, {249, 1}, {350, .7}, {450, .4}, {599, .4}, {650, .2}, {701, 0}, {900, 0}};
    for (const auto& [time, value] : expected) {
        INFO(time);
        CHECK_THAT(output[at(time)], WithinAbs(value, .002));
    }
    // The curves are those of automation.
    for (const double curve : {-100., -30., 60.}) {
        const auto bent = settings({{"attack", 100.}, {"attack-curve", curve}, {"decay", 0.}, {"sustain", 100.}, {"release", 100.}, {"release-curve", curve}});
        const auto line = run(bent, steady(at(500)), {.notes = {{0, at(200)}}}).left;
        for (const double share : {.1, .5, .9}) {
            CHECK_THAT(line[at(100 * share)], WithinAbs(automation_progress(static_cast<int>(curve), share), .002));
            CHECK_THAT(line[at(200 + 100 * share)], WithinAbs(1 - automation_progress(static_cast<int>(curve), share), .002));
        }
    }
}

TEST_CASE("Envelope restarts from its value without a jump", "[audio][envelope]") {
    const auto state = straight({{"attack", 50.}, {"decay", 100.}, {"sustain", 60.}, {"release", 200.}});
    const auto output = run(state, steady(at(800)), {.notes = {{0, at(300)}, {at(400), at(600)}}}).left;
    CHECK_THAT(output[at(400)], WithinAbs(.3, .003));
    CHECK_THAT(output[at(425)], WithinAbs(.65, .003)); // Half the attack from .3 to 1.
    CHECK(largest_step(output) < 1.1 / (50 * ms));

    // Restart or legato while a note is held.
    const std::vector<Note> overlap{{0, at(400)}, {at(200), at(600)}};
    const auto restart = run(state, steady(at(900)), {.notes = overlap}).left;
    CHECK_THAT(restart[at(250)], WithinAbs(1, .003));
    auto legato_state = state;
    std::ranges::find(legato_state.parameters, "retrigger", &DeviceParameter::id)->value = std::int32_t{1};
    const auto legato = run(legato_state, steady(at(900)), {.notes = overlap}).left;
    CHECK_THAT(legato[at(250)], WithinAbs(.6, .003));
    CHECK_THAT(legato[at(599)], WithinAbs(.6, .003));
    CHECK_THAT(legato[at(700)], WithinAbs(.3, .003));
}

TEST_CASE("Envelope notes count in their range and by their velocity", "[audio][envelope]") {
    const auto state = straight({{"attack", 0.}, {"decay", 0.}, {"sustain", 100.}, {"release", 0.}, {"note-low", std::int32_t{48}},
                                 {"note-high", std::int32_t{59}}, {"velocity", 50.}});
    const auto output = run(state, steady(at(500)), {.notes = {{0, at(50), 47}, {at(100), at(150), 48, 127}, {at(200), at(250), 59, 0}, {at(300), at(350), 60}}}).left;
    CHECK(output[at(25)] == 0.f);
    CHECK_THAT(output[at(125)], WithinAbs(1, 1e-6));
    CHECK_THAT(output[at(225)], WithinAbs(.5, 1e-6));
    CHECK(output[at(325)] == 0.f);

    auto wrong = state;
    std::ranges::find(wrong.parameters, "note-high", &DeviceParameter::id)->value = std::int32_t{40};
    CHECK_THROWS_AS(provider().validate(wrong), Error);
}

TEST_CASE("Envelope one shots ignore the end of a note", "[audio][envelope]") {
    const auto state = straight({{"play", std::int32_t{1}}, {"attack", 50.}, {"decay", 100.}, {"sustain", 40.}, {"release", 100.}});
    const auto brief = run(state, steady(at(500)), {.notes = {{0, at(5)}}}).left, lasting = run(state, steady(at(500)), {.notes = {{0, at(450)}}}).left;
    CHECK(brief == lasting);
    CHECK_THAT(brief[at(150)], WithinAbs(.4, .003));
    CHECK_THAT(brief[at(200)], WithinAbs(.2, .003));
    CHECK(brief[at(260)] == 0.f);
}

TEST_CASE("Envelope gates and ducks, and at zero changes nothing", "[audio][envelope]") {
    std::minstd_rand random(1);
    std::uniform_real_distribution<float> spread(-1, 1);
    Signal noise(at(400));
    for (auto& x : noise) x = spread(random);
    const Setup played{.notes = {{at(50), at(200)}}};
    CHECK(run(settings({{"volume", 0.}}), noise, played).left == noise);
    const auto half = run(straight({{"volume", -50.}, {"attack", 10.}, {"decay", 0.}, {"sustain", 100.}, {"release", 10.}}), steady(at(400)), played).left;
    CHECK(half[0] == 1.f);
    CHECK_THAT(half[at(100)], WithinAbs(.5, 1e-6));
    CHECK(half[at(300)] == 1.f);
}

TEST_CASE("Envelope follows a level with hysteresis and hold-off", "[audio][envelope]") {
    const auto state = straight({{"trigger", std::int32_t{by_level}}, {"threshold", -20.}, {"attack", 0.}, {"decay", 0.}, {"sustain", 100.}, {"release", 0.},
                                 {"hold-off", 100.}});
    // -19 dBFS opens, -22 dBFS keeps it open, -24 dBFS closes it.
    Signal key(at(1000));
    const auto tone = [&](double from, double to, double level) {
        for (auto i = at(from); i < at(to); ++i) key[i] = static_cast<float>(std::pow(10, level / 20) * std::sin(2 * std::numbers::pi * 40 * static_cast<double>(i) / rate));
    };
    tone(100, 300, -21);
    tone(300, 400, -19);
    tone(400, 600, -22);
    tone(600, 1000, -24);
    const auto output = run(state, steady(key.size()), {.key = key}).left;
    CHECK(output[at(290)] == 0.f);
    CHECK(output[at(320)] == 1.f);
    CHECK(std::ranges::all_of(std::span(output).subspan(at(320), at(270)), [](float x) { return x == 1.f; }));
    CHECK(output[at(640)] == 0.f);

    // Clicks 40 ms apart, each longer than the window, start it every 100 ms or later.
    Signal clicks(at(1000));
    for (double time = 0; time < 1000; time += 40) clicks[at(time)] = 1;
    auto once = state;
    std::ranges::find(once.parameters, "play", &DeviceParameter::id)->value = std::int32_t{1};
    const auto found = starts(run(once, steady(clicks.size()), {.key = clicks}).left);
    REQUIRE(found.size() > 3);
    for (std::size_t i = 1; i < found.size(); ++i) CHECK(found[i] - found[i - 1] >= at(100));

    // The key filters hide a low tone, and without a key the effect hears its own input.
    auto cut = state;
    std::ranges::find(cut.parameters, "key-low-cut", &DeviceParameter::id)->value = 1000.;
    const auto deaf = run(cut, steady(key.size()), {.key = key}).left;
    CHECK(std::ranges::all_of(deaf, [](float x) { return x == 0.f; }));
    CHECK(run(state, key).left[at(350) + 5] != 0.f);
    CHECK(run(state, key).left[at(200) + 5] == 0.f);
}

TEST_CASE("Envelope hears hits in a dense and uneven loop", "[audio][envelope]") {
    // Decaying noise on sixteenths at 170 BPM between -6 and -20 dBFS over a quiet bed.
    std::minstd_rand random(3);
    std::uniform_real_distribution<float> spread(-1, 1);
    const auto step = at(60'000. / 170 / 4);
    Signal key(step * 32);
    std::vector<std::size_t> expected;
    for (std::size_t hit = 0; hit < 32; ++hit) {
        if (hit % 8 == 3) continue;
        const auto level = std::pow(10, -(6 + 14. * static_cast<double>(hit % 5) / 4) / 20);
        expected.push_back(hit * step);
        for (std::size_t i = 0; i < step; ++i)
            key[hit * step + i] += static_cast<float>(level * std::exp(-static_cast<double>(i) / (15 * ms))) * spread(random);
    }
    for (auto& x : key) x += .003f * spread(random);
    const auto state = straight({{"trigger", std::int32_t{by_hits}}, {"threshold", -36.}, {"attack", 0.}, {"decay", 20.}, {"sustain", 0.}, {"release", 0.},
                                 {"sensitivity", 70.}});
    const auto found = starts(run(state, steady(key.size()), {.key = key}).left);
    REQUIRE(found.size() == expected.size());
    for (std::size_t i = 0; i < found.size(); ++i) CHECK(std::abs(static_cast<double>(found[i]) - static_cast<double>(expected[i])) < 3 * ms);

    // A held tone is one hit, not many.
    Signal held(at(1500));
    for (std::size_t i = at(100); i < held.size(); ++i) held[i] = static_cast<float>(.5 * std::sin(2 * std::numbers::pi * 55 * static_cast<double>(i) / rate));
    CHECK(starts(run(state, steady(held.size()), {.key = held}).left).size() == 1);

    // With look-ahead the envelope is open when the delayed hit arrives.
    auto ahead = state;
    std::ranges::find(ahead.parameters, "lookahead", &DeviceParameter::id)->value = std::int32_t{2};
    Signal click(at(200));
    click[at(100)] = 1;
    const auto early = run(ahead, steady(click.size()), {.key = click});
    CHECK(early.latency == at(2));
    CHECK(starts(early.left).front() <= at(100) + 16);
}

TEST_CASE("Envelope starts on the grid, across tempo changes and from anywhere", "[audio][envelope]") {
    const std::vector<TempoPoint> tempos{{{1}, {0}, 97'000, true}, {{2}, {7680}, 173'000}};
    for (const std::int32_t choice : {2, 3, 7, 8}) {
        const std::int64_t ticks = std::array{120, 160, 240, 320, 360, 480, 640, 720, 960}[static_cast<std::size_t>(choice)];
        INFO(ticks);
        const auto state = straight({{"trigger", std::int32_t{by_tempo}}, {"rate", choice}, {"gate", 50.}, {"attack", 0.}, {"decay", 0.}, {"sustain", 100.}, {"release", 0.}});
        const Setup whole{.clock = Clock(tempos)};
        const auto output = run(state, steady(250'000), whole).left;
        for (std::int64_t i = 0; whole.clock.frame({(i + 1) * ticks}) < output.size(); ++i) {
            const auto on = whole.clock.frame({i * ticks}), off = whole.clock.frame({i * ticks + ticks / 2});
            if (i) CHECK(output[on - 1] == 0.f);
            CHECK(output[on] < .1f);
            CHECK(output[on + 16] == 1.f);
            CHECK(output[off - 1] == 1.f);
            CHECK(output[off + 16] == 0.f);
        }
    }
    // A long release that began before the start is there as well.
    const auto slow = settings({{"trigger", std::int32_t{by_tempo}}, {"rate", std::int32_t{8}}, {"gate", 30.}, {"attack", 40.}, {"decay", 80.}, {"release", 900.}});
    const auto all = run(slow, steady(200'000), {.clock = Clock(tempos)}).left;
    for (const std::uint64_t start : {50'000u, 77'777u}) {
        const auto late = run(slow, steady(200'000 - start), {.start = start, .clock = Clock(tempos)}).left;
        double most = 0;
        for (std::size_t i = 0; i < late.size(); ++i) most = std::max<double>(most, std::abs(late[i] - all[start + i]));
        CHECK(most < 1e-4);
    }
    // A full gate starts again without an end in between.
    const auto full = run(straight({{"trigger", std::int32_t{by_tempo}}, {"gate", 100.}, {"attack", 0.}, {"decay", 0.}, {"sustain", 100.}}), steady(100'000)).left;
    CHECK(std::ranges::all_of(std::span(full).subspan(16), [](float x) { return x == 1.f; }));
}

TEST_CASE("Envelope starts in the middle of notes where it would have been", "[audio][envelope]") {
    std::vector<Note> notes;
    for (std::uint64_t i = 0; i < 20; ++i) notes.push_back({i * 9'000 + 100, i * 9'000 + 100 + 2'000 * (1 + i % 4), static_cast<unsigned>(50 + i)});
    for (const std::int32_t play : {0, 1}) {
        const auto state = settings({{"attack", 30.}, {"decay", 120.}, {"sustain", 40.}, {"release", 400.}, {"play", play}, {"velocity", 60.}});
        const auto whole = run(state, steady(180'000), {.notes = notes}).left;
        for (const std::uint64_t start : {1'000u, 40'000u, 91'234u}) {
            const auto late = run(state, steady(180'000 - start), {.start = start, .notes = notes, .history = true}).left;
            double most = 0;
            for (std::size_t i = 0; i < late.size(); ++i) most = std::max<double>(most, std::abs(late[i] - whole[start + i]));
            INFO(play << ' ' << start);
            CHECK(most < 1e-5);
        }
    }
}

TEST_CASE("Envelope draws, loops and synchronizes its line", "[audio][envelope]") {
    auto state = settings({{"shape", std::int32_t{1}}, {"length", 200.}});
    state = edited(state, "load-shape", {{"shape", std::int32_t{4}}}); // A line from 1 to 0.
    const auto line = run(state, steady(at(600)), {.notes = {{at(50), at(500)}}}).left;
    CHECK(line[0] == 0.f);
    CHECK_THAT(line[at(100)], WithinAbs(.75, .002));
    CHECK_THAT(line[at(200)], WithinAbs(.25, .002));
    CHECK(line[at(260)] == 0.f);
    CHECK(largest_step(line) < .02);

    std::ranges::find(state.parameters, "loop", &DeviceParameter::id)->value = true;
    const auto loop = run(state, steady(at(900)), {.notes = {{0, at(500)}}}).left;
    CHECK_THAT(loop[at(250)], WithinAbs(.75, .002));
    CHECK_THAT(loop[at(550)], WithinAbs(.25, .002)); // The last round ends.
    CHECK(loop[at(700)] == 0.f);

    std::ranges::find(state.parameters, "loop", &DeviceParameter::id)->value = false;
    std::ranges::find(state.parameters, "length-sync", &DeviceParameter::id)->value = std::int32_t{9};
    const auto synced = run(state, steady(at(900)), {.notes = {{0, at(10)}}, .clock = Clock({{{1}, {0}, 90'000}})}).left;
    CHECK_THAT(synced[at(333.333)], WithinAbs(.5, .002));

    // Points: read, add, move, remove, and their limits.
    const auto fresh = settings({});
    CHECK(answer(fresh, "shape-points", {{"first", std::int32_t{0}}}, "points") == 4);
    auto points = edited(edited(fresh, "load-shape", {{"shape", std::int32_t{4}}}), "add-point", {{"time", 25.}, {"value", 80.}, {"curve", std::int32_t{-30}}});
    CHECK(answer(points, "shape-points", {{"first", std::int32_t{0}}}, "points") == 3);
    CHECK(answer(points, "shape-points", {{"first", std::int32_t{1}}}, "time0") == 25);
    CHECK(answer(points, "shape-points", {{"first", std::int32_t{1}}}, "curve0") == -30);
    points = edited(points, "move-point", {{"index", std::int32_t{1}}, {"time", 50.}, {"value", 12.34}, {"curve", std::int32_t{0}}});
    CHECK(answer(points, "shape-points", {{"first", std::int32_t{0}}}, "value1") == 12.34);
    CHECK_THROWS_AS(edited(points, "move-point", {{"index", std::int32_t{0}}, {"time", 5.}, {"value", 0.}, {"curve", std::int32_t{0}}}), Error);
    CHECK_THROWS_AS(edited(points, "move-point", {{"index", std::int32_t{3}}, {"time", 5.}, {"value", 0.}, {"curve", std::int32_t{0}}}), Error);
    CHECK_THROWS_AS(edited(points, "remove-point", {{"index", std::int32_t{0}}}), Error);
    points = edited(points, "remove-point", {{"index", std::int32_t{1}}});
    CHECK(answer(points, "shape-points", {{"first", std::int32_t{0}}}, "points") == 2);
    for (int i = 0; i < 62; ++i) points = edited(points, "add-point", {{"time", 50.}, {"value", 0.}, {"curve", std::int32_t{0}}});
    CHECK_THROWS_AS(edited(points, "add-point", {{"time", 50.}, {"value", 0.}, {"curve", std::int32_t{0}}}), Error);
    provider().validate(points);
    auto broken = points;
    broken.opaque = std::vector<std::uint8_t>{1, 2, 3};
    CHECK_THROWS_AS(provider().validate(broken), Error);
}

TEST_CASE("Envelope query equals the sound", "[audio][envelope]") {
    for (const auto& state : {settings({{"attack", 80.}, {"hold", 20.}, {"decay", 100.}, {"sustain", 30.}, {"release", 150.}}),
                              settings({{"shape", std::int32_t{1}}, {"length", 300.}, {"loop", true}})}) {
        const auto output = run(state, steady(at(800)), {.notes = {{0, at(400)}}}).left;
        for (double time = 10; time < 780; time += 37)
            CHECK_THAT(answer(state, "envelope-curve", {{"time", time}, {"held", 400.}, {"bpm", 120.}}, "value") / 100, WithinAbs(output[at(time)], .003));
    }
}

TEST_CASE("Envelope moves its filter", "[audio][envelope]") {
    const auto tone = [](double frequency) {
        Signal signal(at(600));
        for (std::size_t i = 0; i < signal.size(); ++i) signal[i] = static_cast<float>(std::sin(2 * std::numbers::pi * frequency * static_cast<double>(i) / rate));
        return signal;
    };
    const auto level = [](std::span<const float> signal, double from, double to) {
        double sum = 0;
        for (auto i = at(from); i < at(to); ++i) sum += signal[i] * signal[i];
        return 10 * std::log10(2 * sum / static_cast<double>(at(to) - at(from)) + 1e-20);
    };
    const Setup played{.notes = {{at(200), at(400)}}};
    const auto state = [](std::int32_t filter, double amount) {
        return straight({{"volume", 0.}, {"filter", filter}, {"cutoff", 1000.}, {"resonance", std::numbers::sqrt2 / 2}, {"filter-amount", amount},
                         {"attack", 0.}, {"decay", 0.}, {"sustain", 100.}, {"release", 0.}});
    };
    const auto low = run(state(1, 36), tone(4000), played).left;
    CHECK_THAT(level(low, 100, 190), WithinAbs(-24.6, .5)); // Two octaves above a 12 dB filter, bent by the bilinear transform.
    CHECK_THAT(level(low, 300, 390), WithinAbs(-.3, .3));  // The cutoff is at 8 kHz.
    const auto steep = run(state(2, 36), tone(2000), played).left;
    CHECK_THAT(level(steep, 100, 190), WithinAbs(-24.3, .6));
    CHECK_THAT(level(run(state(2, 0), tone(1000), played).left, 300, 390), WithinAbs(-3.01, .1));
    CHECK_THAT(level(run(state(3, 0), tone(1000), played).left, 300, 390), WithinAbs(0, .1));
    CHECK_THAT(level(run(state(4, 0), tone(100), played).left, 300, 390), WithinAbs(-40, .3));

    // Moving four octaves in 5 ms and changing the response make no click.
    auto sweeping = state(2, 96);
    std::ranges::find(sweeping.parameters, "attack", &DeviceParameter::id)->value = 5.;
    const auto swept = run(sweeping, tone(200), {.notes = {{at(200), at(400)}}, .changes = {{at(300), "filter", std::int32_t{4}}, {at(500), "filter", std::int32_t{0}}}}).left;
    CHECK(largest_step(std::span(swept).subspan(at(20))) < .12);
}

TEST_CASE("Envelope output does not depend on blocks and needs no memory", "[audio][envelope]") {
    std::minstd_rand random(5);
    std::normal_distribution<float> spread(0, .3f);
    Signal noise(40'000), key(noise.size());
    for (std::size_t i = 0; i < noise.size(); ++i) {
        noise[i] = spread(random);
        key[i] = spread(random) * static_cast<float>(std::exp(-static_cast<double>(i % 7'000) / 800));
    }
    const std::vector<Note> notes{{100, 9'000}, {4'001, 12'345}, {20'000, 20'001}, {30'000, 90'000}};
    for (const std::int32_t trigger : {by_notes, by_level, by_hits, by_tempo})
        for (const std::int32_t shape : {0, 1}) {
            const auto state = settings({{"trigger", trigger}, {"shape", shape}, {"lookahead", std::int32_t{trigger == by_hits}}, {"filter", std::int32_t{2}},
                                         {"key-low-cut", 60.}, {"length", 150.}, {"rate", std::int32_t{1}}, {"attack", 20.}, {"release", 60.}});
            const auto reference = run(state, noise, {.block = 512, .notes = notes, .key = key}).left;
            for (const std::size_t block : {1u, 7u, 64u, 100u}) {
                INFO(trigger << ' ' << shape << ' ' << block);
                CHECK(run(state, noise, {.block = block, .notes = notes, .key = key}).left == reference);
            }
            const auto effect = provider().create_processor(state, {rate, 256, 2, true});
            effect->activate();
            effect->reset();
            const Clock clock;
            auto left = noise, right = noise;
            const std::array<ProcessorEvent, 1> on{{{3, 60, 100, 1, true}}};
            begin_allocation_count();
            for (std::size_t from = 0; from + 256 <= left.size(); from += 256) {
                effect->deliver("cutoff", 200. + static_cast<double>(from) / 10);
                effect->process({from, clock.tick(from), 120'000, 4, 4, false, {}, &clock}, on, std::span(left).subspan(from, 256), std::span(right).subspan(from, 256));
            }
            CHECK(end_allocation_count() == 0);
        }
}

TEST_CASE("Envelope settings move without clicks", "[audio][envelope]") {
    const auto state = straight({{"attack", 5.}, {"decay", 50.}, {"sustain", 80.}, {"release", 400.}});
    const auto output = run(state, steady(at(1600)), {.notes = {{0, at(1500)}}, .changes = {{at(200), "sustain", 20.}, {at(300), "volume", -100.},
        {at(400), "volume", 60.}, {at(500), "shape", std::int32_t{1}}, {at(700), "shape", std::int32_t{0}}, {at(800), "trigger", std::int32_t{by_tempo}},
        {at(1300), "trigger", std::int32_t{by_notes}}}}).left;
    CHECK(largest_step(output) < .03);
}

TEST_CASE("Envelope survives a broken sample and any setting", "[audio][envelope]") {
    std::minstd_rand random(6);
    for (int round = 0; round < 80; ++round) {
        auto state = devices().effect_defaults("kj.envelope");
        for (auto& entry : state.parameters) {
            const auto& descriptor = devices().effect_parameter(state, entry.id);
            const auto position = std::uniform_real_distribution(0., 1.)(random);
            const auto edge = random() % 3 == 0 ? std::round(position) : position;
            if (descriptor.kind == ParameterKind::continuous)
                entry.value = std::clamp(scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, edge), descriptor.minimum, descriptor.maximum);
            else if (descriptor.kind == ParameterKind::boolean) entry.value = position > .5;
            else if (descriptor.kind == ParameterKind::choice) entry.value = static_cast<std::int32_t>(std::lround(position * descriptor.maximum));
        }
        Signal input(30'000);
        for (std::size_t i = 0; i < input.size(); ++i) input[i] = static_cast<float>(.5 * std::sin(static_cast<double>(i) * (.002 + .01 * round)));
        input[1'000] = std::numeric_limits<float>::quiet_NaN();
        input[2'000] = std::numeric_limits<float>::infinity();
        const auto result = run(state, input, {.notes = {{500, 9'000}, {9'100, 9'101}, {12'000, 25'000}}});
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x) && std::abs(x) < 100; }));
    }
}

TEST_CASE("Envelope publishes its value, the key and its starts", "[audio][envelope]") {
    Signal key(at(1000));
    for (std::size_t i = at(500); i < key.size(); ++i) key[i] = .5f;
    const auto result = run(straight({{"trigger", std::int32_t{by_level}}, {"attack", 0.}, {"decay", 0.}, {"sustain", 70.}}), steady(key.size()), {.key = key});
    const auto* feed = result.effect->readings();
    REQUIRE(feed);
    REQUIRE(feed->written() == 100);
    const auto quiet = feed->read(40), start = feed->read(50), last = feed->read(99);
    CHECK(((*quiet)[0] == 0.f && (*quiet)[1] == -100.f && (*quiet)[2] == 0.f));
    CHECK((*start)[2] == 1.f);
    CHECK_THAT((*last)[0], WithinAbs(70, .1));
    CHECK_THAT((*last)[1], WithinAbs(-6.02, .1));
    CHECK((*last)[2] == 0.f);

    const auto listened = run(settings({{"trigger", std::int32_t{by_level}}}), steady(key.size()), {.key = key, .changes = {{0, "listen", std::int32_t{1}}}}).left;
    CHECK(listened[at(400)] == 0.f);
    CHECK_THAT(listened[at(900)], WithinAbs(.5, 1e-6));
}
