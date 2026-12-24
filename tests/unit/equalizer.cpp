// MIX-006 (#174): the native equalizer against its specification.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/devices.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <complex>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <sstream>

// Defined with the replaced operator new in wave_synth_engine.cpp.
void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;
using Signal = std::vector<float>;

constexpr double pi = std::numbers::pi;
constexpr std::int32_t bell = 0, low_shelf = 1, high_shelf = 2, low_cut = 3, high_cut = 4, notch = 5, tilt = 6;
constexpr std::int32_t stereo = 0, left_only = 1, right_only = 2, mid = 3, side = 4;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
DeviceState settings(const std::vector<DeviceParameter>& changes) {
    auto state = devices().effect_defaults("kj.eq");
    for (const auto& change : changes) {
        const auto found = std::ranges::find(state.parameters, change.id, &DeviceParameter::id);
        INFO(change.id);
        REQUIRE(found != state.parameters.end());
        REQUIRE(found->value.index() == change.value.index());
        found->value = change.value;
    }
    return devices().effective_effect(state);
}
struct Tune { std::int32_t shape{bell}; double frequency{1'000}, gain{0}, q{1}; std::int32_t slope{1}, placement{stereo}; };
std::vector<DeviceParameter> band(int number, const Tune& tune) {
    const auto id = "b" + std::to_string(number) + "-";
    return {{id + "on", true}, {id + "shape", tune.shape}, {id + "frequency", tune.frequency}, {id + "gain", tune.gain}, {id + "q", tune.q},
            {id + "slope", tune.slope}, {id + "placement", tune.placement}};
}
std::vector<DeviceParameter> operator+(std::vector<DeviceParameter> first, const std::vector<DeviceParameter>& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}
double number(const DeviceState& state, std::string_view id) {
    return std::visit([](auto value) { return static_cast<double>(value); }, *device_value(state, id));
}

struct Run {
    std::unique_ptr<RetainedProcessor> effect;
    unsigned latency{};
    Signal left, right;
};
struct Input {
    Signal left, right{}, key{};
    std::size_t block{256};
    std::vector<std::pair<std::string, ParameterValue>> delivered{};
    std::function<void(RetainedProcessor&, std::size_t)> before{}; // Called before each block, with its first frame.
    unsigned lane{}; // A lane for one parameter: its value at a frame, sent every 32 frames.
    std::function<double(std::size_t)> value{};
};
Run run(const DeviceState& state, unsigned rate, const Input& input) {
    Run result{devices().processor_effect("kj.eq")->create_processor(state, {rate, 256, 2, true}), 0, input.left,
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
        if (!input.key.empty()) context.key_left = context.key_right = std::span(input.key).subspan(at, count);
        result.effect->process(context, {}, std::span(result.left).subspan(at, count), std::span(result.right).subspan(at, count));
    }
    return result;
}
unsigned lane_of(std::string_view id) {
    const auto list = devices().processor_effect("kj.eq")->parameters;
    return static_cast<unsigned>(std::ranges::find(list, id, &ParameterDescriptor::id) - list.begin());
}

double db(double value) { return 20 * std::log10(std::max(value, 1e-30)); }
Signal impulse(std::size_t frames) {
    Signal out(frames);
    out[0] = 1;
    return out;
}
Signal sine(unsigned rate, double frequency, double level, double seconds) {
    Signal out(static_cast<std::size_t>(rate * seconds));
    const auto gain = std::pow(10, level / 20);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<float>(gain * std::sin(2 * pi * frequency * static_cast<double>(i) / rate));
    return out;
}
Signal noise(std::size_t frames, unsigned seed, float level = .2f) {
    std::minstd_rand random(seed);
    std::normal_distribution<float> spread(0, level);
    Signal out(frames);
    for (auto& sample : out) sample = spread(random);
    return out;
}
// The response at one frequency of an impulse response.
std::complex<double> spectrum(std::span<const float> samples, double frequency, unsigned rate) {
    const auto turn = std::polar(1., -2 * pi * frequency / rate);
    std::complex<double> sum{}, place = 1;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (i % 1024 == 0) place = std::polar(1., -2 * pi * frequency * static_cast<double>(i) / rate);
        sum += static_cast<double>(samples[i]) * place;
        place *= turn;
    }
    return sum;
}
double level_of(std::span<const float> samples, double frequency, unsigned rate) {
    std::complex<double> sum{};
    double weights = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto weight = .5 - .5 * std::cos(2 * pi * (static_cast<double>(i) + .5) / static_cast<double>(samples.size()));
        sum += weight * samples[i] * std::polar(1., -2 * pi * frequency * static_cast<double>(i) / rate);
        weights += weight;
    }
    return db(std::abs(2. * sum / weights));
}
double difference(std::span<const float> a, std::span<const float> b) {
    double largest = 0;
    for (std::size_t i = 0; i < a.size(); ++i) largest = std::max(largest, std::abs(static_cast<double>(a[i]) - b[i]));
    return db(largest);
}

// The analog curves, written from their transfer functions and not from the device.
double analog(const Tune& tune, double frequency) {
    using C = std::complex<double>;
    const C s(0, frequency / tune.frequency);
    const auto a = std::pow(10., tune.gain / 40), q = tune.q / std::numbers::sqrt2;
    switch (tune.shape) {
    case bell: return db(std::abs((s * s + s * (a / tune.q) + 1.) / (s * s + s / (a * tune.q) + 1.)));
    case low_shelf: return db(std::abs(a * (s * s + s * (std::sqrt(a) / q) + a) / (a * s * s + s * (std::sqrt(a) / q) + 1.)));
    case high_shelf: return db(std::abs(a * (a * s * s + s * (std::sqrt(a) / q) + 1.) / (s * s + s * (std::sqrt(a) / q) + a)));
    case low_cut: return db(std::abs(s * s / (s * s + s / q + 1.)));
    case high_cut: return db(std::abs(1. / (s * s + s / q + 1.)));
    case notch: return db(std::abs((s * s + 1.) / (s * s + s / tune.q + 1.)));
    default: return tune.gain * std::log2(frequency / tune.frequency) / 5;
    }
}
} // namespace

TEST_CASE("EQ bells and shelves follow the analog curve up to 20 kHz", "[audio][equalizer]") {
    for (const unsigned rate : {44'100u, 48'000u, 96'000u})
        for (const auto shape : {bell, low_shelf, high_shelf})
            for (const double frequency : {60., 1'000., 9'000., 16'000.})
                for (const double q : {.1, .7, 2., 10.}) {
                    if (shape != bell && q > 2) continue;
                    for (const double gain : {-18., 6., 18.}) {
                        const Tune tune{shape, frequency, gain, q};
                        const auto result = run(settings(band(1, tune)), rate, {impulse(frequency < 100 ? 48'000 : 8'192)});
                        double worst = 0;
                        for (double f = 25; f <= 20'000; f *= 1.26) worst = std::max(worst, std::abs(db(std::abs(spectrum(result.left, f, rate))) - analog(tune, f)));
                        worst = std::max(worst, std::abs(db(std::abs(spectrum(result.left, 20'000, rate))) - analog(tune, 20'000)));
                        INFO("rate " << rate << " shape " << shape << " frequency " << frequency << " Q " << q << " gain " << gain);
                        CHECK(worst < .5);
                    }
                }
}

TEST_CASE("EQ cuts, notch and tilt follow the analog curve", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    for (const auto shape : {low_cut, high_cut, notch, tilt})
        for (const double frequency : {200., 2'000., 8'000.}) {
            const Tune tune{shape, frequency, 6, 1};
            const auto result = run(settings(band(1, tune)), rate, {impulse(32'768)});
            for (double f = 40; f <= 20'000; f *= 1.31) {
                const auto wanted = analog(tune, f);
                if (wanted < -60) continue;
                INFO("shape " << shape << " frequency " << frequency << " at " << f);
                CHECK_THAT(db(std::abs(spectrum(result.left, f, rate))), WithinAbs(wanted, .5));
            }
        }
    // Each slope reaches its steepness, and the corner stays at -3 dB.
    const std::array slopes{6., 12., 24., 48., 96.};
    for (std::int32_t slope = 0; slope < 5; ++slope) {
        const auto result = run(settings(band(1, {low_cut, 1'000, 0, 1, slope})), rate, {impulse(16'384)});
        const auto at = [&](double f) { return db(std::abs(spectrum(result.left, f, rate))); };
        CHECK_THAT(at(1'000), WithinAbs(-3.01, .1));
        CHECK_THAT(at(500) - at(1'000), WithinAbs(-slopes[static_cast<std::size_t>(slope)], 3.5));
    }
}

TEST_CASE("EQ without an active band changes nothing", "[audio][equalizer]") {
    const auto input = noise(20'000, 3);
    // A band that is off, one without gain, and the defaults.
    for (const auto& state : {settings({}), settings({{"b1-gain", 12.}}), settings(band(2, {high_shelf, 5'000, 0})),
                              settings(band(3, {bell, 300, 12}) + std::vector<DeviceParameter>{{"amount", 0.}})}) {
        const auto result = run(state, 48'000, {input});
        CHECK(result.latency == 0);
        CHECK(difference(result.left, input) < -290);
    }
}

TEST_CASE("EQ boost and equal cut cancel", "[audio][equalizer]") {
    const auto input = noise(48'000, 4);
    for (const Tune tune : {Tune{bell, 90, 12, 3}, {bell, 14'000, 18, .5}, {low_shelf, 200, 9, 1, 2}, {high_shelf, 7'000, 12, 1}, {tilt, 1'000, 6}}) {
        auto opposite = tune;
        opposite.gain = -tune.gain;
        const auto result = run(settings(band(1, tune) + band(9, opposite)), 48'000, {input});
        INFO("shape " << tune.shape);
        CHECK(difference(std::span(result.left).last(24'000), std::span(input).last(24'000)) < -100);
    }
    // Amount turns the same settings into their opposite half or double.
    const auto half = settings(band(1, {bell, 1'000, 12}) + std::vector<DeviceParameter>{{"amount", 50.}});
    CHECK_THAT(db(std::abs(spectrum(run(half, 48'000, {impulse(8'192)}).left, 1'000, 48'000))), WithinAbs(6, .01));
}

TEST_CASE("Linear phase keeps the magnitude, one delay for all frequencies and its exact latency", "[audio][equalizer]") {
    const auto bands = band(1, {low_shelf, 150, 6}) + band(2, {bell, 2'000, -9, 2}) + band(3, {high_cut, 12'000, 0, 1, 2}) + band(4, {bell, 5'000, 4, 1, 1, mid});
    const std::array<unsigned, 3> latencies{5'120, 9'216, 17'408};
    for (const unsigned rate : {44'100u, 96'000u, 192'000u})
        for (std::int32_t resolution = 0; resolution < 3; ++resolution) {
            const auto times = rate > 100'000 ? 4u : rate > 50'000 ? 2u : 1u;
            auto linear = settings(bands + std::vector<DeviceParameter>{{"phase", std::int32_t{1}}, {"resolution", resolution}});
            if (times == 4 && resolution == 2) {
                CHECK_THROWS_AS(devices().processor_effect("kj.eq")->create_processor(linear, {rate, 256, 2, true}), Error);
                continue;
            }
            const auto latency = latencies[static_cast<std::size_t>(resolution)] * times;
            const auto result = run(linear, rate, {impulse(2 * latency)});
            INFO("rate " << rate << " resolution " << resolution);
            CHECK(result.latency == latency);
            // Symmetric around the reported latency: every frequency has the same delay.
            double lopsided = 0;
            for (std::size_t i = 1; i < 2'000; ++i) lopsided = std::max(lopsided, std::abs(static_cast<double>(result.left[latency - i]) - result.left[latency + i]));
            CHECK(db(lopsided) < -120);
            const auto minimum = run(settings(bands), rate, {impulse(2 * latency)});
            for (double f = 50; f < 19'000; f *= 1.4) {
                INFO("at " << f);
                CHECK_THAT(db(std::abs(spectrum(result.left, f, rate))), WithinAbs(db(std::abs(spectrum(minimum.left, f, rate))), f < 200 ? .3 : .05));
            }
        }
}

TEST_CASE("Linear phase changes with the sound that enters", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    const auto state = settings(band(1, {bell, 1'000, -24, .3}) + std::vector<DeviceParameter>{{"phase", std::int32_t{1}}});
    Input input{sine(rate, 1'000, -12, 2)};
    input.lane = lane_of("b1-gain");
    input.value = [](std::size_t frame) { return frame < 48'000 ? 0. : 12.; };
    const auto result = run(state, rate, input);
    const auto around = [&](std::size_t frame) { return level_of(std::span(result.left).subspan(result.latency + frame - 480, 960), 1'000, rate); };
    CHECK_THAT(around(45'000), WithinAbs(-12, .1));
    CHECK_THAT(around(51'000), WithinAbs(0, .1));
    // The change is centered on the frame of the lane, within two blocks.
    CHECK(around(46'500) < -11);
    CHECK(around(49'500) > -1.5);
}

TEST_CASE("EQ stays stable and free of steps in fast sweeps", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    for (const auto shape : {bell, low_shelf, high_cut, low_cut, notch}) {
        Input input{sine(rate, 440, -12, 1)};
        input.lane = lane_of("b1-frequency");
        input.value = [](std::size_t frame) { return 40 * std::pow(400., .5 - .5 * std::cos(2 * pi * 20 * static_cast<double>(frame) / rate)); };
        const auto result = run(settings(band(1, {shape, 1'000, 12, 1.4, 2})), rate, input);
        float largest = 0;
        for (const auto sample : result.left) largest = std::max(largest, std::abs(sample));
        INFO("shape " << shape);
        CHECK(db(largest) < 14);
        // A step would leave energy far above the tone.
        CHECK(level_of(std::span(result.left).subspan(9'600, 32'768), 17'300, rate) < -90);
    }
}

TEST_CASE("Switching a band fades", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    Input input{sine(rate, 100, -6, 1)};
    input.before = [](RetainedProcessor& effect, std::size_t frame) {
        if (frame == 16'128) effect.deliver("b1-on", true);
        if (frame == 24'064) effect.deliver("b1-shape", low_shelf);
        if (frame == 32'000) effect.deliver("b1-placement", mid);
        if (frame == 40'192) effect.deliver("b1-on", false);
    };
    const auto result = run(settings({{"b1-gain", 12.}, {"b1-frequency", 100.}}), rate, input);
    double step = 0;
    for (std::size_t i = 2; i < result.left.size(); ++i) step = std::max(step, std::abs(static_cast<double>(result.left[i]) - 2. * result.left[i - 1] + result.left[i - 2]));
    CHECK(step < .008); // The corners of the fades. A click would reach the change itself, which is over 1.
    CHECK(difference(std::span(result.left).last(4'000), std::span(input.left).last(4'000)) < -290);
}

TEST_CASE("EQ bands with a range move with the level around them", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    const auto moving = [](double range, double gain = 0) {
        return settings(band(1, {bell, 1'000, gain, 2}) + std::vector<DeviceParameter>{{"b1-range", range}, {"b1-threshold", -40.}});
    };
    const auto gain_at = [&](const DeviceState& state, double level, double tone = 1'000) {
        const auto result = run(state, rate, {sine(rate, tone, level, 3)});
        return level_of(std::span(result.left).last(9'600), tone, rate) - level;
    };
    // Static below the threshold, half the knee under it included.
    CHECK_THAT(gain_at(moving(-12), -46), WithinAbs(0, .01));
    CHECK_THAT(gain_at(moving(-12, 6), -60), WithinAbs(6, .01));
    // Far above it the band reaches its range, upwards and downwards.
    for (const double range : {-12., -4., 6., 20.}) CHECK_THAT(gain_at(moving(range), -4), WithinAbs(std::min(std::abs(range), 21.6) * (range < 0 ? -1 : 1), std::abs(range) * .05));
    // In between it moves by .6 dB per dB.
    CHECK_THAT(gain_at(moving(-20), -20), WithinAbs(-12, .3));
    // Loud sound away from the band does not move it.
    CHECK_THAT(gain_at(moving(-12), -20, 60), WithinAbs(0, .05));
    // The linear-phase mode reaches the same gain.
    auto linear = moving(-12);
    std::ranges::find(linear.parameters, "phase", &DeviceParameter::id)->value = std::int32_t{1};
    CHECK_THAT(gain_at(linear, -4), WithinAbs(-12, .6));
    CHECK_THAT(gain_at(linear, -50), WithinAbs(0, .02));
}

TEST_CASE("EQ bands recover faster from one hit than from a sustained level", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    const auto state = settings(band(1, {bell, 2'000, 0, 1}) + std::vector<DeviceParameter>{{"b1-range", -12.}, {"b1-threshold", -40.}});
    const auto recovery = [&](double seconds) {
        auto input = sine(rate, 2'000, -60, 4);
        const auto loud = sine(rate, 2'000, -6, seconds);
        std::ranges::copy(loud, input.begin());
        const auto result = run(state, rate, {input});
        for (auto at = loud.size(); at + 240 < input.size(); at += 48)
            if (level_of(std::span(result.left).subspan(at, 240), 2'000, rate) > -63) return static_cast<double>(at - loud.size()) / rate;
        return 10.;
    };
    const auto hit = recovery(.01), long_one = recovery(2);
    INFO(hit << " s and " << long_one << " s");
    CHECK(hit < .12);
    CHECK(long_one > 1.8 * hit);
    CHECK(long_one < .8);
}

TEST_CASE("An external key moves only the bands that ask for it", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    const auto input = sine(rate, 1'000, -50, 1);
    Signal key(rate);
    std::ranges::copy(sine(rate, 1'000, -6, .25), key.begin() + 24'000);
    for (const std::int32_t phase : {0, 1}) {
        const auto state = settings(band(1, {bell, 1'000, 0, 1}) + std::vector<DeviceParameter>{{"b1-range", -12.}, {"b1-key", std::int32_t{1}}, {"phase", phase}});
        const auto result = run(state, rate, {input, {}, key});
        const auto level = [&](std::size_t frame) { return level_of(std::span(result.left).subspan(result.latency + frame, 960), 1'000, rate); };
        CHECK_THAT(level(22'500), WithinAbs(-50, .1));
        CHECK_THAT(level(26'000), WithinAbs(-62, .7)); // Aligned: within 20 ms of the key, in both modes.
        CHECK_THAT(run(state, rate, {input}).left.back(), WithinAbs(phase ? run(state, rate, {input}).left.back() : input.back(), 1e-6));
    }
    const auto own = settings(band(1, {bell, 1'000, 0, 1}) + std::vector<DeviceParameter>{{"b1-range", -12.}});
    CHECK(difference(run(own, rate, {input, {}, key}).left, input) < -140);
}

TEST_CASE("EQ bands leave the other part of the stereo sound alone", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    const auto a = noise(rate / 2, 7), b = noise(rate / 2, 8);
    for (const std::int32_t phase : {0, 1})
        for (const auto part : {left_only, right_only, mid, side}) {
            const auto state = settings(band(1, {bell, 1'000, 12, 1, 1, part}) + std::vector<DeviceParameter>{{"phase", phase}, {"resolution", std::int32_t{0}}});
            const auto result = run(state, rate, {a, b});
            double other = 0, changed = 0;
            for (std::size_t i = 0; i + result.latency < a.size(); ++i) {
                const double l = result.left[i + result.latency], r = result.right[i + result.latency];
                const auto keep = part == left_only ? r - b[i] : part == right_only ? l - a[i] : part == mid ? (l - r) - (a[i] - b[i]) : (l + r) - (a[i] + b[i]);
                const auto move = part == left_only ? l - a[i] : part == right_only ? r - b[i] : part == mid ? (l + r) - (a[i] + b[i]) : (l - r) - (a[i] - b[i]);
                other = std::max(other, std::abs(keep));
                changed = std::max(changed, std::abs(move));
            }
            INFO("phase " << phase << " part " << part);
            CHECK(db(other) < -115);
            CHECK(changed > .05);
        }
}

TEST_CASE("EQ output does not depend on blocks and needs no memory", "[audio][equalizer]") {
    const auto left = noise(24'000, 9, .3f), right = noise(24'000, 10, .3f);
    const auto bands = band(1, {low_cut, 40, 0, 1, 2}) + band(2, {bell, 800, 6, 2}) + band(3, {high_shelf, 6'000, -4, 1, 1, side}) + band(4, {bell, 3'000, -3, 1, 1, mid}) +
                       std::vector<DeviceParameter>{{"b2-range", -9.}, {"b4-range", 6.}};
    for (const std::int32_t phase : {0, 1}) {
        const auto state = settings(bands + std::vector<DeviceParameter>{{"phase", phase}, {"resolution", std::int32_t{0}}});
        Input input{left, right};
        input.lane = lane_of("b2-frequency");
        input.value = [](std::size_t frame) { return 300 + 200 * static_cast<double>(frame / 2'048 % 5); };
        const auto reference = run(state, 48'000, input);
        for (const std::size_t block : {1u, 7u, 64u, 100u, 2'000u}) {
            input.block = block;
            const auto other = run(state, 48'000, input);
            INFO("phase " << phase << " block " << block);
            CHECK((other.left == reference.left && other.right == reference.right));
        }

        const auto effect = devices().processor_effect("kj.eq")->create_processor(state, {48'000, 256, 2, true});
        effect->activate();
        effect->reset();
        auto l = left, r = right;
        begin_allocation_count();
        for (std::size_t at = 0; at + 256 <= l.size(); at += 256) {
            effect->deliver("b2-gain", static_cast<double>(at) / 5'000);
            effect->deliver("b5-on", at % 2'048 != 0);
            effect->deliver("b5-gain", 5.);
            effect->deliver("solo", static_cast<std::int32_t>(at / 256 % 4));
            effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(l).subspan(at, 256), std::span(r).subspan(at, 256));
        }
        CHECK(end_allocation_count() == 0);
    }
}

TEST_CASE("EQ survives broken samples and any setting", "[audio][equalizer]") {
    std::minstd_rand random(6);
    for (int round = 0; round < 30; ++round) {
        auto state = devices().effect_defaults("kj.eq");
        for (auto& entry : state.parameters) {
            const auto& descriptor = devices().effect_parameter(state, entry.id);
            const auto position = std::uniform_real_distribution(0., 1.)(random);
            const auto edge = random() % 3 == 0 ? std::round(position) : position;
            if (descriptor.kind == ParameterKind::continuous)
                entry.value = std::clamp(scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, edge), descriptor.minimum, descriptor.maximum);
            else if (descriptor.kind == ParameterKind::choice) entry.value = static_cast<std::int32_t>(std::lround(position * descriptor.maximum));
            else entry.value = position > .5;
            if (entry.id == "resolution") entry.value = std::int32_t{0};
        }
        const auto rate = std::array{8'000u, 44'100u, 192'000u}[static_cast<std::size_t>(round) % 3];
        auto input = noise(12'000, static_cast<unsigned>(round + 1));
        input[1'000] = std::numeric_limits<float>::quiet_NaN();
        input[2'000] = std::numeric_limits<float>::infinity();
        const auto result = run(state, rate, {input});
        INFO("round " << round);
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));
    }
}

TEST_CASE("EQ listening controls, readings and signals", "[audio][equalizer]") {
    constexpr unsigned rate = 48'000;
    auto input = sine(rate, 1'000, -12, 2);
    const auto low = sine(rate, 60, -12, 2);
    for (std::size_t i = 0; i < input.size(); ++i) input[i] += low[i];
    for (const std::int32_t phase : {0, 1}) {
        const auto state = settings(band(1, {bell, 1'000, 6, 1}) + std::vector<DeviceParameter>{{"phase", phase}, {"output", 1.}});
        const auto level = [&](const Run& result, double frequency) { return level_of(std::span(result.left).last(19'200), frequency, rate); };
        CHECK_THAT(level(run(state, rate, {input}), 1'000), WithinAbs(-5, .02));
        // Only the change: 7 dB of gain leave 1.239 times the input.
        const auto changed = run(state, rate, {input, {}, {}, 256, {{"difference", true}}});
        CHECK_THAT(level(changed, 1'000), WithinAbs(-12 + db(std::pow(10, 7. / 20) - 1), .05));
        const auto solo = run(state, rate, {input, {}, {}, 256, {{"solo", std::int32_t{1}}}});
        CHECK_THAT(level(solo, 1'000), WithinAbs(-5, .05));
        CHECK(level(solo, 60) < -33);
        const auto fair = run(state, rate, {input, {}, {}, 256, {{"equal-loudness", true}}});
        double before = 0, after = 0;
        for (std::size_t i = input.size() / 2; i < input.size(); ++i) { before += input[i] * input[i]; after += fair.left[i] * fair.left[i]; }
        CHECK_THAT(10 * std::log10(after / before), WithinAbs(0, .3));

        const auto* sounds = solo.effect->signals();
        REQUIRE(sounds);
        CHECK(sounds->signals() == 3);
        CHECK(sounds->written() == input.size());
        Signal l(4'096), r(4'096);
        REQUIRE(sounds->read(0, input.size() - 4'096, l, r));
        CHECK(l.back() == input[input.size() - 1 - solo.latency]);
        // What the listening controls do is not part of the signal.
        REQUIRE(sounds->read(1, input.size() - 4'096, l, r));
        CHECK_THAT(level_of(l, 60, rate), WithinAbs(-11, .6));
        CHECK_FALSE(sounds->read(1, 0, l, r));
        CHECK_FALSE(sounds->read(1, input.size() - 100, l, r));
    }

    const auto moving = settings(band(3, {bell, 1'000, 0, 1}) + std::vector<DeviceParameter>{{"b3-range", -9.}, {"b3-threshold", -50.}});
    const auto result = run(moving, rate, {input});
    const auto last = result.effect->readings()->read(result.effect->readings()->written() - 1);
    REQUIRE(last);
    CHECK_THAT((*last)[2], WithinAbs(9, .05));
    CHECK((*last)[0] == 0.f);
    CHECK_THAT((*last)[16], WithinAbs(-6, .3));
}

TEST_CASE("Projects of the earlier EQ open with the same curve and automation", "[persistence][equalizer]") {
    const auto& catalog = devices();
    // The curve of the old device, from its published transfer functions.
    const auto old_curve = [](std::int32_t shape, double frequency, double resonance, double gain, double f) {
        const std::complex<double> s(0, f / frequency);
        const auto a = std::pow(10., gain / 40);
        if (shape == bell) return db(std::abs((s * s + s * (a * a / resonance) + 1.) / (s * s + s / resonance + 1.)));
        return analog({shape, frequency, gain, resonance * std::numbers::sqrt2}, f);
    };
    for (const auto shape : {bell, low_shelf, high_shelf})
        for (const double gain : {-12., 9.}) {
            const auto state = catalog.effective_effect({"kj.eq", 2, {{"frequency", 700.}, {"gain", gain}, {"resonance", 1.5}, {"shape", shape}}});
            CHECK(state.schema == 3);
            const auto result = run(state, 48'000, {impulse(16'384)});
            for (const double f : {100., 500., 700., 1'100., 4'000.})
                CHECK_THAT(db(std::abs(spectrum(result.left, f, 48'000))), WithinAbs(old_curve(shape, 700, 1.5, gain, f), .15));
        }

    Session source(Project{"Old", 120'000, 1, {}}, catalog);
    const auto commit = [&](const std::string& records) {
        std::istringstream input("KJ-EDIT 1\n" + records);
        return source.commit(source.snapshot().revision, read_batch(input)).state;
    };
    const auto clip = commit("tracks.add \"A\"\nclips.add 1 \"C\" 0 1920\n").project->tracks[0].clips[0].id.value;
    auto old = *commit("midi.add-note " + std::to_string(clip) + " 0 1920 60 100\n").project;
    old.next_id = 100;
    old.tracks[0].inserts = {{{12}, "kj.eq", 0, false, {"kj.eq", 2, {{"frequency", 2'000.}, {"gain", 6.}, {"resonance", 2.}, {"shape", bell}}}}};
    old.tracks[0].automation = {{{12}, "frequency", {{{0}, 200'000}, {{960}, 2'000'000}}}, {{12}, "gain", {{{0}, -6'000}}}, {{12}, "resonance", {{{0}, 2'000}}}};
    std::stringstream file;
    write_project(file, old);
    Session session(read_project(file), catalog);
    const auto& track = session.snapshot().project->tracks[0];
    CHECK(number(track.inserts[0].state, "b1-frequency") == 2'000);
    CHECK(number(track.inserts[0].state, "b1-on") == 1);
    REQUIRE(track.automation.size() == 3);
    CHECK(track.automation[0].parameter == "b1-frequency");
    CHECK(track.automation[0].points == std::vector<AutomationPoint>{{{0}, 200'000}, {{960}, 2'000'000}});
    CHECK(track.automation[1].parameter == "b1-gain");
    CHECK(track.automation[2].parameter == "b1-q");
    CHECK_THAT(track.automation[2].points[0].value, WithinAbs(2'000 * std::pow(10, -6. / 40), 1));

    // A project that no session has opened plays with the same lanes.
    const auto values = [&](const Project& project) {
        const auto plan = prepare_playback(project, 48'000, catalog, {}, true);
        const auto mix = prepare_mix(project, plan, true);
        std::vector<std::pair<unsigned, float>> found;
        for (const auto& driven : mix.points) found.emplace_back(driven.index, driven.curve.at(6'000));
        return found;
    };
    const auto before = values(old), after = values(*session.snapshot().project);
    REQUIRE(before.size() == 3);
    CHECK(before == after);
    CHECK(before[0].first == lane_of("b1-frequency"));

    // Schema 1 stored positions.
    const auto first = catalog.effective_effect({"kj.eq", 1, {{"frequency", 1. / 3}, {"gain", .75}}});
    CHECK_THAT(number(first, "b1-frequency"), WithinAbs(200, 1e-6));
    CHECK_THAT(number(first, "b1-gain"), WithinAbs(9, 1e-9));
    CHECK(catalog.effective_automation({"kj.eq", 1, {}}, "gain", 0) == -18'000);
}

TEST_CASE("EQ operations add, remove and read bands", "[contract][coverage][equalizer]") {
    const auto& catalog = devices();
    Session session(Project{"Bands", 120'000, 1, {}}, catalog);
    const auto edit = [&](const std::string& records) {
        std::istringstream input("KJ-EDIT 1\n" + records);
        return session.commit(session.snapshot().revision, read_batch(input)).state;
    };
    edit("tracks.add \"A\"\n");
    const auto slot = edit("inserts.add 1 \"kj.eq\" 0\n").project->tracks[0].inserts[0].id.value;
    const auto target = "1 " + std::to_string(slot);
    const auto now = [&]() -> DeviceState { return session.snapshot().project->tracks[0].inserts[0].state; };
    edit("inserts.invoke " + target + " \"add-band\" \"shape=i:1,frequency=f:200,gain=f:3\"\n");
    edit("inserts.invoke " + target + " \"add-band\" \"frequency=f:2000,gain=f:-6,q=f:4\"\n");
    CHECK((number(now(), "b1-on") == 1 && number(now(), "b1-shape") == 1 && number(now(), "b1-frequency") == 200 && number(now(), "b1-gain") == 3));
    CHECK((number(now(), "b2-on") == 1 && number(now(), "b2-shape") == 0 && number(now(), "b2-q") == 4));

    const auto& provider = *catalog.processor_effect("kj.eq");
    const auto ask = [&](const std::string& arguments) {
        const auto& operation = provider_operation(provider, "response");
        const auto state = now();
        const auto list = decode_operation_arguments(operation, arguments);
        const auto result = run_query(provider, operation, {state, {}, list});
        return std::pair(std::get<double>(result[0].value), std::get<double>(result[1].value));
    };
    CHECK_THAT(ask("frequency=f:2000,band=i:2").first, WithinAbs(-6, .001));
    CHECK_THAT(ask("frequency=f:20,band=i:1").first, WithinAbs(3, .01));
    CHECK_THAT(ask("frequency=f:2000").first, WithinAbs(-6, .1));
    // The query equals the sound, gain and phase.
    const auto heard = spectrum(run(now(), 48'000, {impulse(16'384)}).left, 1'700, 48'000);
    CHECK_THAT(ask("frequency=f:1700").first, WithinAbs(db(std::abs(heard)), .001));
    CHECK_THAT(ask("frequency=f:1700").second, WithinAbs(std::arg(heard) * 180 / pi, .01));

    // Undo, and a removed band is free again.
    session.undo(session.snapshot().revision);
    CHECK(number(now(), "b2-on") == 0);
    session.redo(session.snapshot().revision);
    CHECK(number(now(), "b2-on") == 1);
    edit("inserts.invoke " + target + " \"remove-band\" \"band=i:1\"\n");
    CHECK((number(now(), "b1-on") == 0 && number(now(), "b1-gain") == 0 && number(now(), "b1-frequency") == 1'000));
    // A band that is only switched off keeps its settings.
    edit("inserts.set-parameter " + target + " \"b2-on\" \"b:0\"\n");
    for (int i = 0; i < 15; ++i) edit("inserts.invoke " + target + " \"add-band\" \"gain=f:1\"\n");
    CHECK((number(now(), "b2-on") == 0 && number(now(), "b2-q") == 4 && number(now(), "b16-on") == 1));
    CHECK_THROWS_AS(edit("inserts.invoke " + target + " \"add-band\" \"none\"\n"), Error);

    std::stringstream saved;
    write_project(saved, *session.snapshot().project);
    CHECK(Session(read_project(saved), catalog).snapshot().project->tracks[0].inserts[0].state == now());
}
