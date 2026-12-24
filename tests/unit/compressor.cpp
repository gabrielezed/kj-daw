// MIX-004 (#172): the native compressor against its specification.
#include <kj/composition.hpp>
#include <kj/devices.hpp>

#include "dsp/oversampler.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <complex>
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

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
DeviceState settings(std::initializer_list<DeviceParameter> changes) {
    auto state = devices().effect_defaults("kj.compressor");
    for (const auto& change : changes) {
        const auto found = std::ranges::find(state.parameters, change.id, &DeviceParameter::id);
        REQUIRE(found != state.parameters.end());
        REQUIRE(found->value.index() == change.value.index());
        found->value = change.value;
    }
    return devices().effective_effect(state);
}
constexpr std::int32_t clean = 0, punch = 1, glue = 2, opto = 3, variable_mu = 4;

struct Run {
    std::unique_ptr<RetainedProcessor> effect;
    unsigned latency{};
    Signal left, right;
};
struct Input {
    Signal left, right{}, key{};
    std::size_t block{256};
    std::vector<std::pair<std::string, ParameterValue>> delivered{};
};
Run run(const DeviceState& state, unsigned rate, const Input& input) {
    Run result{devices().processor_effect("kj.compressor")->create_processor(state, {rate, 256, 2, true}), 0, input.left,
               input.right.empty() ? input.left : input.right};
    result.latency = result.effect->activate().latency;
    result.effect->reset();
    for (const auto& [id, value] : input.delivered) REQUIRE(result.effect->deliver(id, value));
    for (std::size_t at = 0; at < result.left.size(); at += input.block) {
        const auto count = std::min(input.block, result.left.size() - at);
        ProcessorContext context{at, {}, 120'000, 4, 4, false};
        if (!input.key.empty()) context.key_left = context.key_right = std::span(input.key).subspan(at, count);
        result.effect->process(context, {}, std::span(result.left).subspan(at, count), std::span(result.right).subspan(at, count));
    }
    return result;
}

Signal sine(unsigned rate, double frequency, double level, double seconds) {
    Signal out(static_cast<std::size_t>(rate * seconds));
    const auto gain = std::pow(10, level / 20);
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<float>(gain * std::sin(2 * std::numbers::pi * frequency * static_cast<double>(i) / rate));
    return out;
}
double peak(std::span<const float> samples) {
    double result = 0;
    for (const auto x : samples) result = std::max(result, std::abs(static_cast<double>(x)));
    return result;
}
double db(double value) { return 20 * std::log10(value); }
std::complex<double> tone(std::span<const float> samples, double frequency, unsigned rate) {
    std::complex<double> sum{};
    double weights = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto weight = .5 - .5 * std::cos(2 * std::numbers::pi * (static_cast<double>(i) + .5) / static_cast<double>(samples.size()));
        sum += weight * samples[i] * std::polar(1., -2 * std::numbers::pi * frequency * static_cast<double>(i) / rate);
        weights += weight;
    }
    return 2. * sum / weights;
}
// The gain that a constant signal gets at every sample, in decibels.
std::vector<double> reductions(const Run& result, const Signal& input) {
    std::vector<double> out;
    for (std::size_t i = result.latency; i < input.size(); ++i) out.push_back(-db(result.left[i] / input[i - result.latency]));
    return out;
}
double static_output(const DeviceState& state, double level) {
    const auto& provider = *devices().processor_effect("kj.compressor");
    const std::vector<DeviceParameter> arguments{{"level", level}};
    const auto result = run_query(provider, provider_operation(provider, "static-curve"), {state, {}, arguments});
    return std::get<double>(result.front().value);
}
} // namespace

TEST_CASE("Compressor levels at rest match the published curve", "[audio][compressor]") {
    for (const auto style : {clean, punch, glue, opto, variable_mu})
        for (const auto level : {-40., -24., -18., -12., -6., 0.}) {
            // The long release holds the peaks of the sine.
            const auto state = settings({{"style", style}, {"auto-release", false}, {"release", 2000.}, {"attack", 2.}, {"knee", 6.},
                                         {"makeup", 3.}, {"mix", 80.}});
            const auto result = run(state, 48'000, {sine(48'000, 997, level, 1.5)});
            const auto measured = db(std::abs(tone(std::span<const float>(result.left).last(24'000), 997, 48'000)));
            INFO("style " << style << " level " << level);
            CHECK_THAT(measured, WithinAbs(static_output(state, level), .1));
        }
    // The formula itself: four to one above the threshold, a quadratic inside the knee, and the range.
    const auto hard = settings({{"knee", 0.}});
    CHECK_THAT(static_output(hard, -18), WithinAbs(-18, 1e-9));
    CHECK_THAT(static_output(hard, -6), WithinAbs(-15, 1e-9));
    CHECK_THAT(static_output(settings({}), -18), WithinAbs(-18 - .75 * 36 / 24, 1e-9));
    CHECK_THAT(static_output(settings({{"knee", 0.}, {"range", 5.}}), 0), WithinAbs(-5, 1e-9));
    CHECK_THAT(static_output(settings({{"knee", 0.}, {"ratio", 100.}}), 0), WithinAbs(-17.82, 1e-9));
    CHECK_THAT(static_output(settings({{"knee", 0.}, {"auto-makeup", true}}), -30), WithinAbs(-30 + 13.5 / 2, 1e-9));
    // The ratio of Variable-Mu grows with the level.
    const auto valve = settings({{"style", variable_mu}, {"knee", 0.}});
    const auto slope = [&](double level) { return static_output(valve, level + 1) - static_output(valve, level); };
    CHECK((slope(-17) > slope(-10) && slope(-10) > slope(-1)));
}

TEST_CASE("Compressor times are one time constant at every rate", "[audio][compressor]") {
    for (const auto rate : {44'100u, 48'000u, 96'000u, 192'000u})
        for (const std::int32_t factor : {0, 2}) {
            // A constant signal steps from -30 to 0 dBFS after 0.1 s and back after 0.6 s.
            // The edges take 0.2 ms: oversampling would show the real peaks beside a hard one.
            Signal input(rate * 12 / 10, .0316228f);
            std::fill(input.begin() + rate / 10, input.begin() + rate * 6 / 10, 1.f);
            const auto edge = rate / 5'000;
            for (const auto at : {rate / 10, rate * 6 / 10})
                for (unsigned i = 0; i < edge; ++i) {
                    const auto part = static_cast<float>(.5 - .5 * std::cos(std::numbers::pi * (i + .5) / edge));
                    input[at - edge / 2 + i] = at < rate / 2 ? std::lerp(.0316228f, 1.f, part) : std::lerp(1.f, .0316228f, part);
                }
            const auto crossing = [&](const DeviceState& state, double after, bool falling) {
                const auto result = run(state, rate, {input});
                const auto amounts = reductions(result, input);
                const auto start = static_cast<std::size_t>(after * rate);
                for (std::size_t i = start; i < amounts.size(); ++i)
                    if (falling ? amounts[i] < 13.5 * std::exp(-1) : amounts[i] > 13.5 * (1 - std::exp(-1)))
                        return static_cast<double>(i - start) / rate * 1000;
                return 0.;
            };
            INFO("rate " << rate << " oversampling " << factor);
            const auto attack = settings({{"knee", 0.}, {"attack", 20.}, {"release", 50.}, {"auto-release", false}, {"oversampling", factor}});
            CHECK_THAT(crossing(attack, .1, false), WithinAbs(20, 1));
            const auto release = settings({{"knee", 0.}, {"attack", .5}, {"release", 50.}, {"auto-release", false}, {"oversampling", factor}});
            CHECK_THAT(crossing(release, .6, true), WithinAbs(50, 2.5));
        }
}

TEST_CASE("Automatic release tells single hits from a sustained level", "[audio][compressor]") {
    constexpr unsigned rate = 48'000;
    const auto state = settings({{"knee", 0.}, {"attack", 1.}, {"threshold", -24.}});
    // The time until half of the reduction is gone, after a loud part of this length.
    std::vector<double> times;
    for (const auto seconds : {.005, .02, .05, .1, .2, .4, .8, 1.6}) {
        const auto loud = static_cast<std::size_t>(seconds * rate);
        auto input = sine(rate, 1'000, -6, seconds + 3);
        for (std::size_t i = loud; i < input.size(); ++i) input[i] *= .01f;
        const auto result = run(state, rate, {input});
        const auto gain = [&](std::size_t i) { return db(peak(std::span<const float>(result.left).subspan(i, 48)) / peak(std::span<const float>(input).subspan(i, 48))); };
        const auto start = -gain(loud);
        std::size_t at = loud;
        while (at + 96 < input.size() && -gain(at) > start / 2) at += 48;
        times.push_back(static_cast<double>(at - loud) / rate * 1000);
    }
    for (std::size_t i = 1; i < times.size(); ++i) {
        INFO(times[i - 1] << " ms, then " << times[i] << " ms");
        CHECK(times[i] >= times[i - 1] - 1);
        CHECK(times[i] < times[i - 1] * 3 + 5); // No step between the two behaviors.
    }
    CHECK(times.back() > times.front() * 4);
}

TEST_CASE("Compressor leaves a signal without reduction untouched", "[audio][compressor]") {
    std::minstd_rand random(3);
    std::uniform_real_distribution<float> spread(-.1f, .1f);
    Signal input(20'000);
    for (auto& x : input) x = spread(random);
    for (const std::int32_t factor : {0, 1, 2})
        for (const std::int32_t ahead : {0, 3})
            for (const std::int32_t target : {0, 1, 2}) {
                const auto result = run(settings({{"threshold", -10.}, {"knee", 0.}, {"oversampling", factor}, {"lookahead", ahead}, {"target", target}}),
                                        48'000, {input});
                INFO("oversampling " << factor << " look-ahead " << ahead << " target " << target);
                CHECK(result.latency == (ahead ? 240u : 0u) + (factor == 0 ? 0u : factor == 1 ? 39u : 45u));
                CHECK(std::equal(result.left.begin() + result.latency, result.left.end(), input.begin()));
            }
}

TEST_CASE("Compressor mix adds in phase", "[audio][compressor]") {
    std::minstd_rand random(4);
    std::normal_distribution<float> spread(0, .2f);
    Signal input(48'000);
    for (auto& x : input) x = spread(random);
    for (const std::int32_t factor : {0, 1, 2}) {
        const auto at = [&](double mix) {
            return run(settings({{"mix", mix}, {"makeup", 6.}, {"oversampling", factor}, {"lookahead", std::int32_t{2}}}), 48'000, {input}).left;
        };
        const auto dry = at(0), wet = at(100), half = at(50);
        double worst = 0;
        for (std::size_t i = 0; i < input.size(); ++i) worst = std::max(worst, std::abs(half[i] - (static_cast<double>(dry[i]) + wet[i]) / 2));
        CHECK(db(worst) < -100);
    }
}

TEST_CASE("Compressor keeps a bass tone clean with automatic release", "[audio][compressor]") {
    // 6 dB of reduction on 60 Hz.
    const auto result = run(settings({{"knee", 0.}, {"threshold", -14.}}), 48'000, {sine(48'000, 60, -6, 4)});
    const auto rest = std::span<const float>(result.left).last(96'000);
    const auto first = std::abs(tone(rest, 60, 48'000));
    double power = 0;
    for (int harmonic = 2; harmonic < 20; ++harmonic) power += std::norm(tone(rest, 60. * harmonic, 48'000));
    INFO("level " << db(first));
    CHECK_THAT(db(first), WithinAbs(-12, .1));
    CHECK(10 * std::log10(power) - db(first) < -60);
}

TEST_CASE("Compressor oversampling lowers aliasing", "[audio][compressor]") {
    // A 15 kHz tone with a reduction that follows the wave. Its third harmonic folds back to 3 kHz.
    std::array<double, 3> alias{};
    for (const std::int32_t factor : {0, 1, 2}) {
        const auto result = run(settings({{"attack", .005}, {"release", 1.}, {"auto-release", false}, {"knee", 0.}, {"oversampling", factor}}),
                                48'000, {sine(48'000, 15'000, 0, 1)});
        const auto rest = std::span<const float>(result.left).last(24'000);
        alias[static_cast<std::size_t>(factor)] = db(std::abs(tone(rest, 3'000, 48'000)) / std::abs(tone(rest, 15'000, 48'000)));
    }
    INFO(alias[0] << " " << alias[1] << " " << alias[2]);
    CHECK((alias[1] < alias[0] - 6 && alias[2] < alias[1] - 6));
}

TEST_CASE("Compressor keys stay aligned with look-ahead", "[audio][compressor]") {
    constexpr unsigned rate = 48'000;
    const Signal input(rate, .1f);
    Signal key(rate);
    std::fill(key.begin() + 20'000, key.begin() + 21'000, 1.f);
    for (const std::int32_t ahead : {0, 4})
        for (const std::int32_t factor : {0, 2}) {
            const auto result = run(settings({{"attack", .005}, {"knee", 0.}, {"lookahead", ahead}, {"oversampling", factor}, {"release", 1.}, {"auto-release", false}}),
                                    rate, {input, {}, key});
            std::size_t start = result.latency + 100;
            while (std::abs(result.left[start] - .1f) < .01f) ++start;
            // The reduction starts one look-ahead before the hit.
            const auto expected = 20'000. + result.latency - (ahead ? 480 : 0);
            INFO("look-ahead " << ahead << " oversampling " << factor);
            CHECK_THAT(static_cast<double>(start), WithinAbs(expected, 3));
        }
    // Key filters: a low key is ignored above its cut.
    const auto low = sine(rate, 60, 0, 1);
    const auto open = run(settings({}), rate, {input, {}, low}), cut = run(settings({{"key-low-cut", 1'000.}}), rate, {input, {}, low});
    CHECK(open.left.back() < .05f);
    CHECK_THAT(cut.left.back(), WithinAbs(.1, 1e-4));
}

TEST_CASE("Compressor link and target choose what is reduced", "[audio][compressor]") {
    constexpr unsigned rate = 48'000;
    const auto loud = sine(rate, 500, 0, 1), quiet = sine(rate, 700, -30, 1);
    const auto levels = [&](std::initializer_list<DeviceParameter> changes) {
        const auto result = run(settings(changes), rate, {loud, quiet});
        return std::pair(db(std::abs(tone(std::span<const float>(result.left).last(rate / 2), 500, rate))),
                         db(std::abs(tone(std::span<const float>(result.right).last(rate / 2), 700, rate))));
    };
    const auto linked = levels({}), alone = levels({{"link", 0.}});
    CHECK(linked.second < -40);
    CHECK_THAT(alone.second, WithinAbs(-30, .01));
    CHECK_THAT(alone.first, WithinAbs(linked.first, .2));

    // A sum passes the side target, a difference passes the mid target.
    auto opposite = loud;
    for (auto& x : opposite) x = -x;
    const auto side_of_sum = run(settings({{"target", std::int32_t{2}}}), rate, {loud, loud});
    CHECK((side_of_sum.left == loud));
    const auto mid_of_difference = run(settings({{"target", std::int32_t{1}}}), rate, {loud, opposite});
    CHECK((mid_of_difference.left == loud));
    const auto mid_of_sum = run(settings({{"target", std::int32_t{1}}}), rate, {loud, loud});
    CHECK(peak(std::span<const float>(mid_of_sum.left).last(1'000)) < .5);
}

TEST_CASE("Compressor output does not depend on blocks and needs no memory", "[audio][compressor]") {
    std::minstd_rand random(5);
    std::normal_distribution<float> spread(0, .3f);
    Signal left(30'000), right(30'000), key(30'000);
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto swell = static_cast<float>(1 + std::sin(static_cast<double>(i) / 2'000)) / 2;
        left[i] = swell * spread(random);
        right[i] = swell * spread(random);
        key[i] = swell * spread(random);
    }
    for (const auto style : {clean, punch, glue, opto, variable_mu})
        for (const bool external : {false, true}) {
            const auto state = settings({{"style", style}, {"link", 40.}, {"hold", 20.}, {"lookahead", std::int32_t{1}}, {"oversampling", style % 3},
                                         {"key-low-cut", 80.}, {"key-high-cut", 9'000.}});
            const auto reference = run(state, 48'000, {left, right, external ? key : Signal{}});
            CHECK(std::ranges::all_of(reference.left, [](float x) { return std::isfinite(x); }));
            for (const std::size_t block : {1u, 7u, 64u, 100u}) {
                const auto other = run(state, 48'000, {left, right, external ? key : Signal{}, block});
                INFO("style " << style << " block " << block);
                CHECK((other.left == reference.left && other.right == reference.right));
            }
        }

    auto state = settings({{"oversampling", std::int32_t{2}}, {"link", 0.}, {"hold", 200.}});
    const auto effect = devices().processor_effect("kj.compressor")->create_processor(state, {48'000, 256, 2, true});
    effect->activate();
    effect->reset();
    begin_allocation_count();
    for (std::size_t at = 0; at + 256 <= left.size(); at += 256) {
        effect->deliver("threshold", -30. + static_cast<double>(at) / 5'000);
        effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(left).subspan(at, 256), std::span(right).subspan(at, 256));
    }
    CHECK(end_allocation_count() == 0);
}

TEST_CASE("Compressor survives a broken sample and any setting", "[audio][compressor]") {
    std::minstd_rand random(6);
    const auto& provider = *devices().processor_effect("kj.compressor");
    for (int round = 0; round < 60; ++round) {
        auto state = devices().effect_defaults("kj.compressor");
        for (auto& entry : state.parameters) {
            const auto& descriptor = devices().effect_parameter(state, entry.id);
            const auto position = std::uniform_real_distribution(0., 1.)(random);
            const auto edge = random() % 3 == 0 ? std::round(position) : position;
            if (descriptor.kind == ParameterKind::continuous)
                entry.value = std::clamp(scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, edge), descriptor.minimum, descriptor.maximum);
            else if (descriptor.kind == ParameterKind::choice) entry.value = static_cast<std::int32_t>(std::lround(position * descriptor.maximum));
            else entry.value = position > .5;
        }
        auto input = sine(48'000, 40 + 200 * round, 6, .2);
        input[1'000] = std::numeric_limits<float>::quiet_NaN();
        input[2'000] = std::numeric_limits<float>::infinity();
        const auto result = run(state, round % 2 ? 44'100 : 192'000, {input});
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x) && std::abs(x) < 1e4f; }));
        (void)provider;
    }
}

TEST_CASE("Compressor listening controls and readings", "[audio][compressor]") {
    constexpr unsigned rate = 48'000;
    const auto state = settings({{"knee", 0.}, {"makeup", 6.}, {"lookahead", std::int32_t{1}}, {"key-low-cut", 200.}});
    const auto input = sine(rate, 1'000, -6, 2);
    const auto level = [&](Run& result) { return db(peak(std::span<const float>(result.left).last(rate / 10))); };
    auto normal = run(state, rate, {input});
    CHECK_THAT(level(normal), WithinAbs(-9, .1)); // 9 dB of reduction and 6 dB of makeup.
    auto unchanged = run(state, rate, {input, {}, {}, 256, {{"listen", std::int32_t{3}}}});
    CHECK_THAT(level(unchanged), WithinAbs(-6, .01));
    auto difference = run(state, rate, {input, {}, {}, 256, {{"listen", std::int32_t{1}}}});
    CHECK(level(difference) < -3);
    auto fair = run(state, rate, {input, {}, {}, 256, {{"equal-loudness", true}}});
    CHECK_THAT(level(fair), WithinAbs(-6, .5));
    auto key = run(state, rate, {input, {}, {}, 256, {{"listen", std::int32_t{2}}}});
    CHECK_THAT(level(key), WithinAbs(-6, .3));

    const auto* feed = normal.effect->readings();
    REQUIRE(feed);
    CHECK(feed->written() == 200);
    const auto last = feed->read(199);
    REQUIRE(last);
    CHECK_THAT((*last)[0], WithinAbs(-6, .1));
    CHECK_THAT((*last)[1], WithinAbs(-6, .3));
    CHECK_THAT((*last)[2], WithinAbs(9, .2));
    CHECK((*last)[2] == (*last)[3]);
    CHECK_THAT((*last)[4], WithinAbs(-9, .1));
}

TEST_CASE("Compressor opens settings of the earlier schemas", "[persistence][compressor]") {
    const auto& catalog = devices();
    const DeviceState second{"kj.compressor", 2, {{"attack", 5.1}, {"makeup", 2.}, {"ratio", 8.}, {"release", 200.}, {"threshold", -20.}}};
    const auto opened = catalog.effective_effect(second);
    CHECK(opened.schema == 3);
    CHECK(opened.parameters.size() == 18);
    const auto value = [&](std::string_view id) { return *device_value(opened, id); };
    CHECK((value("attack") == ParameterValue{5.1} && value("ratio") == ParameterValue{8.} && value("threshold") == ParameterValue{-20.}));
    CHECK((value("knee") == ParameterValue{0.} && value("auto-release") == ParameterValue{false}));
    const auto first = catalog.effective_effect({"kj.compressor", 1, {{"threshold", .5}}});
    CHECK(*device_value(first, "threshold") == ParameterValue{-30.});
    CHECK(catalog.effective_automation({"kj.compressor", 1, {}}, "threshold", 500'000) == -30'000);
    CHECK(catalog.effective_automation(second, "threshold", -12'000) == -12'000);
}

TEST_CASE("Oversampling keeps the band and rejects images", "[audio][compressor]") {
    using kj::native::dsp::Oversampler;
    for (const unsigned factor : {2u, 4u})
        for (const auto frequency : {100., 5'000., 15'000., 20'000.}) {
            Oversampler rates;
            const auto input = sine(48'000, frequency, 0, .5);
            Signal high(input.size() * factor), back(input.size());
            for (std::size_t at = 0; at < input.size(); at += 240) {
                rates.up(factor, std::span(input).subspan(at, 240), std::span(high).subspan(at * factor, 240 * factor));
                rates.down(factor, std::span<const float>(high).subspan(at * factor, 240 * factor), std::span(back).subspan(at, 240));
            }
            INFO("factor " << factor << " frequency " << frequency);
            const auto rest = std::span<const float>(back).last(12'000);
            const auto delay = Oversampler::latency(factor);
            double worst = 0;
            for (std::size_t i = 12'000; i < back.size(); ++i) worst = std::max(worst, std::abs(static_cast<double>(back[i]) - input[i - delay]));
            CHECK(db(worst) < -80);
            CHECK_THAT(db(std::abs(tone(rest, frequency, 48'000))), WithinAbs(0, .01));
            const auto image = std::abs(tone(std::span<const float>(high).last(12'000 * factor), 48'000 - frequency, 48'000 * factor));
            CHECK(db(image) < -90);
        }
}

// A plain sample loop, written from the published equations and docs/engineering/native-compressor.md without any code of
// the device: Giannoulis, Massberg and Reiss, JAES 60 (2012), equation 4 and the smooth decoupled detector.
TEST_CASE("Every compressor style equals an independent model", "[audio][compressor]") {
    constexpr unsigned rate = 48'000;
    constexpr double threshold = -26, ratio = 6, knee = 8, attack = 4, release = 90;
    // Noise bursts of changing level over a tone, different in each channel.
    std::minstd_rand random(172);
    std::uniform_real_distribution<float> noise(-1, 1);
    Input input;
    for (std::size_t i = 0; i < rate; ++i) {
        const auto beat = i % 9'600;
        const auto burst = std::exp(-static_cast<float>(beat) / 1'500) * (i / 9'600 % 2 ? .8f : .3f);
        const auto low = .15f * std::sin(static_cast<float>(i % rate) * .0144f);
        input.left.push_back(low + burst * noise(random));
        input.right.push_back(low + .6f * burst * noise(random));
    }
    for (const auto style : {clean, punch, glue, opto, variable_mu}) {
        const auto result = run(settings({{"style", style}, {"threshold", threshold}, {"ratio", ratio}, {"knee", knee}, {"attack", attack},
                                          {"release", release}, {"auto-release", false}}), rate, input);
        const auto keep = [](double ms) { return std::exp(-1000 / (rate * ms)); };
        const auto width = style == opto ? knee + 18 : knee;
        std::array<double, 2> mean{};
        double held = 0, first = 0, reduction = 0, light = 0, up = 0, down = 0, worst = 0, deepest = 0;
        for (std::size_t i = 0; i < input.left.size(); ++i) {
            if (i % 16 == 0) {
                auto rise = attack, fall = release;
                if (style == punch) rise /= 2.146;
                if (style == glue) rise *= 1 + 2 * std::exp(-reduction / 2);
                if (style == opto) {
                    light += (reduction - light) * (1 - std::exp(-16. / (rate * 2.)));
                    fall *= 1 + 4 * light / (light + 6);
                }
                if (style == variable_mu) fall *= 1 + 2 * std::exp(-reduction / 4);
                up = keep(rise);
                down = keep(fall);
            }
            const std::array<double, 2> x{input.left[i], input.right[i]};
            auto level = std::max(std::abs(x[0]), std::abs(x[1]));
            if (style == glue || style == opto) {
                const auto slow = keep(style == glue ? 10 : 20);
                for (std::size_t c = 0; c < 2; ++c) mean[c] = slow * mean[c] + (1 - slow) * x[c] * x[c];
                level = std::sqrt(2 * std::max(mean[0], mean[1]));
            }
            const auto loud = db(std::max(level, 1e-9)), over = loud - threshold;
            double wanted = 0;
            if (style == variable_mu) {
                // The loop itself: the reduction that answers the output it causes, found by bisection.
                const auto above = over + knee / 2;
                double low = 0, high = std::max(above, 0.);
                for (int step = 0; step < 50; ++step) {
                    const auto guess = (low + high) / 2, out = above - guess;
                    (above > 0 && (ratio - 1) * out * out / (out + 6 + knee / 2) > guess ? low : high) = guess;
                }
                wanted = low;
            } else if (2 * over > width) wanted = loud - (threshold + over / ratio);
            else if (2 * over > -width) wanted = -(1 / ratio - 1) * (over + width / 2) * (over + width / 2) / (2 * width);
            held = std::max(wanted, down * held + (1 - down) * wanted);
            first = up * first + (1 - up) * held;
            reduction = style == punch ? up * reduction + (1 - up) * first : first;
            deepest = std::max(deepest, reduction);
            const auto gain = std::pow(10, -reduction / 20);
            worst = std::max({worst, std::abs(result.left[i] - x[0] * gain), std::abs(result.right[i] - x[1] * gain)});
        }
        INFO("style " << style << " deepest reduction " << deepest);
        CHECK(deepest > 6);
        CHECK(worst < 1e-6); // -120 dBFS
    }
}
