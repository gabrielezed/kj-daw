// MIX-005 (#173): the native limiter against its specification.
#include <kj/composition.hpp>
#include <kj/devices.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <complex>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <random>

// Defined with the replaced operator new in wave_synth_engine.cpp.
void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;
using Signal = std::vector<float>;

constexpr std::int32_t transparent = 0, balanced = 1, loud = 2;
constexpr double pi = std::numbers::pi;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
DeviceState settings(std::initializer_list<DeviceParameter> changes) {
    auto state = devices().effect_defaults("kj.limiter");
    for (const auto& change : changes) {
        const auto found = std::ranges::find(state.parameters, change.id, &DeviceParameter::id);
        REQUIRE(found != state.parameters.end());
        REQUIRE(found->value.index() == change.value.index());
        found->value = change.value;
    }
    return devices().effective_effect(state);
}

struct Run {
    std::unique_ptr<RetainedProcessor> effect;
    unsigned latency{};
    Signal left, right;
};
struct Input {
    Signal left, right{};
    std::size_t block{256};
    std::vector<std::pair<std::string, ParameterValue>> delivered{};
    // Called before each block, with its first frame.
    std::function<void(RetainedProcessor&, std::size_t)> before{};
    // A lane for one parameter: its value at a frame, sent every 32 frames.
    unsigned lane{};
    std::function<double(std::size_t)> value{};
};
Run run(const DeviceState& state, unsigned rate, const Input& input) {
    Run result{devices().processor_effect("kj.limiter")->create_processor(state, {rate, 256, 2, true}), 0, input.left,
               input.right.empty() ? input.left : input.right};
    result.latency = result.effect->activate().latency;
    result.effect->reset();
    for (const auto& [id, value] : input.delivered) REQUIRE(result.effect->deliver(id, value));
    std::vector<ProcessorParameter> points;
    for (std::size_t at = 0; at < result.left.size(); at += input.block) {
        const auto count = std::min(input.block, result.left.size() - at);
        if (input.before) input.before(*result.effect, at);
        ProcessorContext context{at, {}, 120'000, 4, 4, false};
        points.clear();
        if (input.value)
            for (std::size_t i = 0; i < count; ++i)
                if ((at + i) % parameter_point_frames == 0) points.push_back({static_cast<unsigned>(i), input.lane, input.value(at + i)});
        context.parameters = points;
        result.effect->process(context, {}, std::span(result.left).subspan(at, count), std::span(result.right).subspan(at, count));
    }
    return result;
}

double db(double value) { return 20 * std::log10(value); }
Signal sine(unsigned rate, double frequency, double level, double seconds, double phase = 0) {
    Signal out(static_cast<std::size_t>(rate * seconds));
    const auto gain = std::pow(10, level / 20);
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<float>(gain * std::sin(2 * pi * frequency * static_cast<double>(i) / rate + phase));
    return out;
}
std::complex<double> tone(std::span<const float> samples, double frequency, unsigned rate) {
    std::complex<double> sum{};
    double weights = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto weight = .5 - .5 * std::cos(2 * pi * (static_cast<double>(i) + .5) / static_cast<double>(samples.size()));
        sum += weight * samples[i] * std::polar(1., -2 * pi * frequency * static_cast<double>(i) / rate);
        weights += weight;
    }
    return 2. * sum / weights;
}

// A true-peak meter that shares nothing with the device: 16 phases of a sinc of 128 samples under a Blackman-Harris window,
// where the device doubles the rate in steps with Kaiser windows.
constexpr std::size_t reach = 64, phases = 16;
double true_peak(std::span<const float> samples, std::size_t from = 0, std::size_t to = ~std::size_t{}) {
    static const auto taps = [] {
        std::array<std::array<float, 2 * reach>, phases> table{};
        for (std::size_t p = 0; p < phases; ++p)
            for (std::size_t k = 0; k < 2 * reach; ++k) {
                const auto x = static_cast<double>(k) - (reach - 1.) - static_cast<double>(p) / phases, u = (x + reach) / (2. * reach);
                const auto window = .35875 - .48829 * std::cos(2 * pi * u) + .14128 * std::cos(4 * pi * u) - .01168 * std::cos(6 * pi * u);
                table[p][k] = static_cast<float>(window * (x == 0 ? 1. : std::sin(pi * x) / (pi * x)));
            }
        return table;
    }();
    float largest = 0;
    // The end of a recording is not a peak, so the last samples only serve as neighbors.
    for (std::size_t n = std::max(from, reach); n + reach < std::min(samples.size(), to); ++n) {
        const auto* first = samples.data() + n + 1 - reach;
        float near = 0;
        for (std::size_t k = reach - 4; k < reach + 4; ++k) near = std::max(near, std::abs(first[k]));
        if (near < .4f * largest) continue; // Too far below the peak so far to pass it.
        for (const auto& phase : taps) {
            float sum = 0;
            for (std::size_t k = 0; k < 2 * reach; ++k) sum += phase[k] * first[k];
            largest = std::max(largest, std::abs(sum));
        }
    }
    return db(std::max(largest, 1e-9f));
}

std::map<std::string, Signal> hard_signals(std::size_t frames) {
    std::minstd_rand random(173);
    std::uniform_real_distribution<float> flat(-1, 1);
    std::normal_distribution<float> bell(0, .3f);
    std::map<std::string, Signal> list;
    const auto make = [&](const char* name, auto sample) {
        auto& signal = list[name];
        for (std::size_t i = 0; i < frames; ++i) signal.push_back(static_cast<float>(sample(i)));
    };
    const auto wave = [](double share, double phase) {
        return [=](std::size_t i) { return std::sin(2 * pi * share * static_cast<double>(i) + phase); };
    };
    // The tones of EBU Tech 3341: their samples miss the peak by up to 3 dB.
    make("quarter rate, 0 degrees", wave(1. / 4, 0));
    make("quarter rate, 45 degrees", wave(1. / 4, pi / 4));
    make("sixth of the rate, 60 degrees", wave(1. / 6, pi / 3));
    make("eighth of the rate, 67.5 degrees", wave(1. / 8, pi * 3 / 8));
    make("slowly turning phase", wave(.2501, .3));
    make("0.40 of the rate", wave(.4013, .1));
    make("0.45 of the rate", wave(.4513, .1));
    make("0.48 of the rate", wave(.4813, .2));
    make("white noise", [&](std::size_t) { return flat(random); });
    make("normal noise", [&](std::size_t) { return bell(random); });
    make("random signs", [&](std::size_t) { return flat(random) > 0 ? 1 : -1; });
    make("slow square", [](std::size_t i) { return i / 37 % 2 ? 1 : -1; });
    make("fast square", [](std::size_t i) { return i / 3 % 2 ? 1 : -1; });
    make("clicks", [](std::size_t i) { return i % 701 == 500 ? 1 : i % 701 == 501 ? (i / 701 % 2 ? 1 : -1) : 0; });
    make("alternating bursts", [](std::size_t i) { return i % 1311 < 16 ? (i % 2 ? 1 : -1) : i % 911 < 8 ? (i & 2 ? 1 : -1) : 0; });
    make("bass and hits", [&](std::size_t i) { return std::sin(.007 * static_cast<double>(i)) + .5 * flat(random) * std::exp(-static_cast<double>(i % 2'400) / 400); });
    return list;
}
} // namespace

TEST_CASE("Limiter output stays under its true-peak ceiling", "[audio][limiter]") {
    // Each signal meets every style and oversampling. The other settings change from run to run.
    constexpr std::array rates{44'100u, 48'000u, 96'000u};
    constexpr std::array lookaheads{.1, .3, 1., 5.}, releases{200., 1., 20., 5.};
    constexpr std::array gains{24., 6., 14.}, ceilings{-1., 0., -12.};
    constexpr std::array links{100., 0.};
    std::size_t turn = 0;
    for (const auto& [name, signal] : hard_signals(6'000))
        for (std::int32_t factor = 0; factor < 3; ++factor)
            for (const auto style : {transparent, balanced, loud}) {
                ++turn;
                const auto pick = [&](const auto& values, std::size_t stride) { return values[turn / stride % values.size()]; };
                const auto top = pick(ceilings, 1);
                const auto state = settings({{"gain", pick(gains, 1)}, {"ceiling", top}, {"style", style}, {"oversampling", factor},
                                             {"lookahead", pick(lookaheads, 1)}, {"release", pick(releases, 3)}, {"auto-release", turn % 5 != 0},
                                             {"link", pick(links, 2)}});
                auto other = signal;
                for (std::size_t i = 0; i < other.size(); ++i) other[i] *= -.7f;
                const auto result = run(state, pick(rates, 5), {signal, other});
                INFO(name << ", oversampling " << factor << ", style " << style << ", look-ahead " << pick(lookaheads, 1) << ", gain " << pick(gains, 1));
                CHECK(std::max(true_peak(result.left), true_peak(result.right)) <= top + .05);
            }
}

TEST_CASE("Limiter leaves sound under the ceiling alone and reports its exact latency", "[audio][limiter]") {
    for (const auto rate : {44'100u, 48'000u, 96'000u, 192'000u})
        for (std::int32_t factor = 0; factor < 3; ++factor) {
            auto input = sine(rate, 997, -14, .1);
            const auto high = sine(rate, 20'000, -14, .1, 1), low = sine(rate, 31, -14, .1);
            for (std::size_t i = 0; i < input.size(); ++i) input[i] += high[i] + low[i];
            const auto result = run(settings({{"oversampling", factor}, {"ceiling", 0.}}), rate, {input});
            double worst = 0;
            for (std::size_t i = result.latency + 400; i < input.size(); ++i)
                worst = std::max(worst, std::abs(static_cast<double>(result.left[i]) - input[i - result.latency]));
            INFO("rate " << rate << " oversampling " << factor << " latency " << result.latency);
            CHECK(db(worst) < -100);
            CHECK(result.latency < rate / 100);
            // Nothing but oversampling, which needs a new instance, moves the latency.
            CHECK(run(settings({{"oversampling", factor}, {"lookahead", .1}, {"style", loud}}), rate, {Signal(1)}).latency == result.latency);
        }
}

TEST_CASE("Limiter gain adds level until the ceiling", "[audio][limiter]") {
    const auto result = run(settings({{"gain", 6.}}), 48'000, {sine(48'000, 1'000, -20, .3)});
    CHECK_THAT(db(std::abs(tone(std::span<const float>(result.left).last(4'800), 1'000, 48'000))), WithinAbs(-14, .001));
}

TEST_CASE("Limiter keeps a bass tone clean with automatic release", "[audio][limiter]") {
    for (const auto style : {transparent, balanced, loud}) {
        const auto result = run(settings({{"style", style}, {"ceiling", 0.}, {"gain", 6.}}), 48'000, {sine(48'000, 50, 0, 2.5)});
        const auto rest = std::span<const float>(result.left).last(24'000);
        const auto first = std::abs(tone(rest, 50, 48'000));
        double power = 0;
        for (int harmonic = 2; harmonic < 20; ++harmonic) power += std::norm(tone(rest, 50. * harmonic, 48'000));
        INFO("style " << style);
        // The tone rests at the ceiling, no lower.
        CHECK_THAT(db(first), WithinAbs(-.1, .02));
        CHECK(10 * std::log10(power) - db(first) < (style == transparent ? -100 : -60));
    }
}

TEST_CASE("Limiter recovers fast from one hit and slowly from a sustained level", "[audio][limiter]") {
    constexpr unsigned rate = 48'000;
    const auto recovery = [&](std::int32_t style, double loud_seconds) {
        // A quiet constant shows the gain after the loud part ends.
        Signal input(rate * 3, .001f);
        const auto end = static_cast<std::size_t>(rate * (.1 + loud_seconds));
        for (std::size_t i = rate / 10; i < end; ++i) input[i] = static_cast<float>(std::sin(.13 * static_cast<double>(i)));
        const auto result = run(settings({{"style", style}, {"ceiling", 0.}, {"gain", 12.}}), rate, {input});
        const auto open = .001 * std::pow(10, 12. / 20);
        std::size_t at = input.size() - 1;
        while (at > end && std::abs(db(result.left[at] / open)) < .1) --at;
        return static_cast<double>(at - end - result.latency) / rate * 1000;
    };
    double before = 1e9;
    for (const auto style : {transparent, balanced, loud}) {
        const auto hit = recovery(style, 1. / rate), held = recovery(style, 1.);
        INFO("style " << style << ": " << hit << " ms after a click, " << held << " ms after a second");
        CHECK(hit < 105); // 100 ms, and the filters around the click.
        CHECK(held > hit * 3);
        CHECK(hit < before);
        before = hit;
    }
}

TEST_CASE("Limiter styles rise in loudness", "[audio][limiter]") {
    // Drum-like bursts over a tone.
    std::minstd_rand random(9);
    std::uniform_real_distribution<float> noise(-1, 1);
    Signal input;
    for (std::size_t i = 0; i < 72'000; ++i)
        input.push_back(.3f * std::sin(static_cast<float>(i % 48'000) * .0288f) + noise(random) * std::exp(-static_cast<float>(i % 9'600) / 900));
    std::array<double, 3> levels{};
    for (const auto style : {transparent, balanced, loud}) {
        const auto result = run(settings({{"style", style}, {"gain", 9.}}), 48'000, {input});
        double power = 0;
        for (const auto x : std::span<const float>(result.left).last(48'000)) power += static_cast<double>(x) * x;
        levels[static_cast<std::size_t>(style)] = 10 * std::log10(power / 48'000);
    }
    INFO(levels[0] << " " << levels[1] << " " << levels[2]);
    CHECK((levels[1] > levels[0] + .1 && levels[2] > levels[1] + .1));
}

TEST_CASE("Limiter links sustained reduction and shares short peaks by its link", "[audio][limiter]") {
    constexpr unsigned rate = 48'000;
    const auto quiet = sine(rate, 700, -30, 2);
    const auto change = [&](const Signal& strong, double link, std::size_t from, std::size_t count) {
        const auto result = run(settings({{"ceiling", 0.}, {"gain", 12.}, {"link", link}}), rate, {strong, quiet});
        double most = 0;
        for (std::size_t i = from; i < from + count; ++i)
            if (const auto dry = quiet[i]; std::abs(dry) > .02f) most = std::max(most, 12 - db(std::abs(result.right[i + result.latency] / dry)));
        return most;
    };
    Signal click(quiet.size());
    click[rate] = 1;
    CHECK(change(click, 0, rate - 200, 400) < .01);
    CHECK_THAT(change(click, 50, rate - 200, 400), WithinAbs(6, .3));
    CHECK_THAT(change(click, 100, rate - 200, 400), WithinAbs(12.1, .5));
    // The image does not drift under a steady tone, whatever the link is.
    CHECK_THAT(change(sine(rate, 100, 0, 2), 0, rate * 3 / 2, 4'000), WithinAbs(12.1, .3));
}

TEST_CASE("Limiter ceiling holds while its settings move", "[audio][limiter]") {
    constexpr unsigned rate = 48'000;
    std::minstd_rand random(11);
    std::uniform_real_distribution<float> noise(-1, 1);
    Signal input(rate);
    for (std::size_t i = 0; i < input.size(); ++i) input[i] = noise(random) * (i / 3'000 % 2 ? 1.f : .3f);
    const auto position = [](std::string_view id) {
        const auto list = devices().processor_effect("kj.limiter")->parameters;
        return static_cast<unsigned>(std::ranges::find(list, id, &ParameterDescriptor::id) - list.begin());
    };
    Input gain{input};
    gain.lane = position("gain");
    gain.value = [](std::size_t frame) { return 15 + 15 * std::sin(static_cast<double>(frame) / 1'500); };
    CHECK(true_peak(run(settings({}), rate, gain).left) <= -1 + .05);

    Input lookahead{input};
    lookahead.lane = position("lookahead");
    lookahead.value = [](std::size_t frame) { return 2.6 + 2.4 * std::sin(static_cast<double>(frame) / 2'000); };
    CHECK(true_peak(run(settings({{"gain", 18.}}), rate, lookahead).left) <= -1 + .05);

    Input live{input};
    live.before = [](RetainedProcessor& effect, std::size_t frame) {
        effect.deliver("style", static_cast<std::int32_t>(frame / 2'048 % 3));
        effect.deliver("auto-release", frame / 5'120 % 2 == 0);
        effect.deliver("lookahead", frame / 3'072 % 2 ? .1 : 5.);
        effect.deliver("release", frame / 1'024 % 2 ? 1. : 300.);
        effect.deliver("link", frame / 1'536 % 2 ? 0. : 100.);
    };
    CHECK(true_peak(run(settings({{"gain", 18.}}), rate, live).left) <= -1 + .05);

    // A moving ceiling belongs to the sound that enters with it and glides for about 5 ms.
    Input ceiling{input};
    ceiling.lane = position("ceiling");
    ceiling.value = [](std::size_t frame) { return -10 + 9 * std::sin(static_cast<double>(frame) / 4'000); };
    const auto moved = run(settings({{"gain", 24.}, {"release", 5.}, {"auto-release", false}}), rate, ceiling);
    for (std::size_t at = 2'000; at + 1'000 < input.size(); at += 480) {
        double highest = -20;
        for (std::size_t frame = at - 480; frame < at + 480; frame += 32) highest = std::max(highest, ceiling.value(frame));
        const auto peak = true_peak(moved.left, at + moved.latency, at + moved.latency + 480 + reach);
        INFO("frame " << at);
        CHECK(peak <= highest + .05);
        CHECK(peak > highest - 4);
    }
}

TEST_CASE("Limiter output does not depend on blocks and needs no memory", "[audio][limiter]") {
    std::minstd_rand random(5);
    std::normal_distribution<float> spread(0, .5f);
    Signal left(9'000), right(9'000);
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto swell = static_cast<float>(1 + std::sin(static_cast<double>(i) / 900)) / 2;
        left[i] = swell * spread(random);
        right[i] = swell * spread(random);
    }
    for (std::int32_t factor = 0; factor < 3; ++factor) {
        const auto state = settings({{"style", factor}, {"link", 40.}, {"gain", 9.}, {"oversampling", factor}});
        Input input{left, right};
        input.lane = 3;
        input.value = [](std::size_t frame) { return 1 + static_cast<double>(frame / 2'048 % 4); }; // Look-ahead
        const auto reference = run(state, 48'000, input);
        for (const std::size_t block : {1u, 7u, 64u, 100u}) {
            input.block = block;
            const auto other = run(state, 48'000, input);
            INFO("oversampling " << factor << " block " << block);
            CHECK((other.left == reference.left && other.right == reference.right));
        }
    }

    const auto effect = devices().processor_effect("kj.limiter")->create_processor(settings({{"oversampling", std::int32_t{2}}}), {48'000, 256, 2, true});
    effect->activate();
    effect->reset();
    begin_allocation_count();
    for (std::size_t at = 0; at + 256 <= left.size(); at += 256) {
        effect->deliver("gain", static_cast<double>(at) / 500);
        effect->deliver("lookahead", at % 2'048 ? 5. : .1);
        effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(left).subspan(at, 256), std::span(right).subspan(at, 256));
    }
    CHECK(end_allocation_count() == 0);
}

TEST_CASE("Limiter survives broken samples and any setting", "[audio][limiter]") {
    std::minstd_rand random(6);
    for (int round = 0; round < 24; ++round) {
        auto state = devices().effect_defaults("kj.limiter");
        for (auto& entry : state.parameters) {
            const auto& descriptor = devices().effect_parameter(state, entry.id);
            const auto position = std::uniform_real_distribution(0., 1.)(random);
            const auto edge = random() % 3 == 0 ? std::round(position) : position;
            if (descriptor.kind == ParameterKind::continuous)
                entry.value = std::clamp(scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, edge), descriptor.minimum, descriptor.maximum);
            else if (descriptor.kind == ParameterKind::choice) entry.value = static_cast<std::int32_t>(std::lround(position * descriptor.maximum));
            else entry.value = position > .5;
        }
        const auto rate = std::array{8'000u, 44'100u, 192'000u}[static_cast<std::size_t>(round) % 3];
        Signal input(6'000);
        for (std::size_t i = 0; i < input.size(); ++i) input[i] = static_cast<float>(2 * std::sin(.01 * (round + 1) * static_cast<double>(i)));
        input[1'000] = std::numeric_limits<float>::quiet_NaN();
        input[2'000] = std::numeric_limits<float>::infinity();
        input[3'000] = 1e30f;
        const auto result = run(state, rate, {input});
        INFO("round " << round);
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));
        CHECK(true_peak(result.left) <= std::get<double>(*device_value(state, "ceiling")) + .05);
    }
}

TEST_CASE("Limiter listening controls and readings", "[audio][limiter]") {
    constexpr unsigned rate = 48'000;
    const auto state = settings({{"gain", 12.}, {"ceiling", -3.}});
    const auto input = sine(rate, 1'000, -6, 1.5);
    const auto level = [&](const Run& result) { return db(std::abs(tone(std::span<const float>(result.left).last(rate / 10), 1'000, rate))); };
    const auto normal = run(state, rate, {input});
    CHECK_THAT(level(normal), WithinAbs(-3.1, .01));
    // What is missing from +6 dBFS to -3.1 dBFS.
    const auto difference = run(state, rate, {input, {}, 256, {{"listen", std::int32_t{1}}}});
    CHECK_THAT(level(difference), WithinAbs(db(std::pow(10, 6. / 20) - std::pow(10, -3.1 / 20)), .01));
    const auto fair = run(state, rate, {input, {}, 256, {{"equal-loudness", true}}});
    CHECK_THAT(level(fair), WithinAbs(-6, .2));

    const auto* feed = normal.effect->readings();
    REQUIRE(feed);
    CHECK(feed->written() == 150);
    const auto last = feed->read(149);
    REQUIRE(last);
    CHECK_THAT((*last)[0], WithinAbs(6, .02));
    CHECK_THAT((*last)[1], WithinAbs(9.1, .02));
    CHECK((*last)[1] == (*last)[2]);
    CHECK_THAT((*last)[3], WithinAbs(-3.1, .02));
}

TEST_CASE("Limiter opens settings of the earlier schemas", "[persistence][limiter]") {
    const auto& catalog = devices();
    const DeviceState second{"kj.limiter", 2, {{"ceiling", -3.}, {"release", 60.}}};
    const auto opened = catalog.effective_effect(second);
    CHECK(opened.schema == 3);
    CHECK(opened.parameters.size() == 8);
    const auto value = [&](std::string_view id) { return *device_value(opened, id); };
    CHECK((value("ceiling") == ParameterValue{-3.} && value("release") == ParameterValue{60.}));
    CHECK((value("link") == ParameterValue{100.} && value("auto-release") == ParameterValue{false} && value("gain") == ParameterValue{0.}));
    const auto first = catalog.effective_effect({"kj.limiter", 1, {{"ceiling", .5}}});
    CHECK((*device_value(first, "ceiling") == ParameterValue{-10.} && *device_value(first, "release") == ParameterValue{105.}));
    CHECK(catalog.effective_automation({"kj.limiter", 1, {}}, "ceiling", 500'000) == -10'000);
    CHECK(catalog.effective_automation(second, "ceiling", -12'000) == -12'000);
}
