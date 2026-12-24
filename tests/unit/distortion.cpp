// MIX-008 (#192): the native distortion against its specification.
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
constexpr std::int32_t clip = 0, high_gain = 4, fold = 6;
constexpr std::int32_t styles = 7;
constexpr double pi = std::numbers::pi;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
const InstrumentProvider& provider() { return *devices().processor_effect("kj.distortion"); }
DeviceState settings(const std::vector<DeviceParameter>& changes) {
    auto state = devices().effect_defaults("kj.distortion");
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
    Signal left, right{}, key{};
    std::size_t block{256};
    std::vector<std::pair<std::string, ParameterValue>> delivered{};
    // Delivered before the block that starts at `change_at`.
    std::size_t change_at{~std::size_t{}};
    std::vector<std::pair<std::string, ParameterValue>> change{};
    // A lane for one parameter: its value at a frame, sent every 32 frames.
    unsigned lane{};
    std::function<double(std::size_t)> value{};
};
Run run(const DeviceState& state, unsigned rate, const Input& input) {
    Run result{provider().create_processor(state, {rate, 256, 2, true}), 0, input.left, input.right.empty() ? input.left : input.right};
    result.latency = result.effect->activate().latency;
    result.effect->reset();
    for (const auto& [id, value] : input.delivered) REQUIRE(result.effect->deliver(id, value));
    std::vector<ProcessorParameter> points;
    for (std::size_t at = 0; at < result.left.size(); at += input.block) {
        const auto count = std::min(input.block, result.left.size() - at);
        points.clear();
        if (input.value)
            for (std::size_t i = 0; i < count; ++i)
                if ((at + i) % parameter_point_frames == 0) points.push_back({static_cast<unsigned>(i), input.lane, input.value(at + i)});
        if (at == input.change_at) for (const auto& [id, value] : input.change) REQUIRE(result.effect->deliver(id, value));
        ProcessorContext context{at, {}, 120'000, 4, 4, false};
        context.parameters = points;
        if (!input.key.empty()) context.key_left = context.key_right = std::span(input.key).subspan(at, count);
        result.effect->process(context, {}, std::span(result.left).subspan(at, count), std::span(result.right).subspan(at, count));
    }
    return result;
}

double db(double value) { return 20 * std::log10(std::max(value, 1e-15)); }
Signal sine(unsigned rate, double frequency, double level, double seconds) {
    Signal out(static_cast<std::size_t>(rate * seconds));
    const auto gain = std::pow(10, level / 20);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<float>(gain * std::sin(2 * pi * frequency * static_cast<double>(i) / rate));
    return out;
}
Signal sum(Signal a, const Signal& b) {
    for (std::size_t i = 0; i < a.size(); ++i) a[i] += b[i];
    return a;
}
double rms(std::span<const float> samples) {
    double total = 0;
    for (const auto x : samples) total += static_cast<double>(x) * x;
    return std::sqrt(total / static_cast<double>(samples.size()));
}
double peak(std::span<const float> samples) {
    double result = 0;
    for (const auto x : samples) result = std::max(result, std::abs(static_cast<double>(x)));
    return result;
}
double difference(std::span<const float> a, std::span<const float> b) {
    double result = 0;
    for (std::size_t i = 0; i < a.size(); ++i) result = std::max(result, std::abs(static_cast<double>(a[i]) - b[i]));
    return result;
}
// The power of a tone with a whole number of cycles in the signal, as RMS squared.
double power(std::span<const float> samples, double frequency, unsigned rate) {
    std::complex<double> total{}, wave{1};
    const auto turn = -2 * pi * frequency / rate;
    const auto step = std::polar(1., turn);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (i % 512 == 0) wave = std::polar(1., turn * static_cast<double>(i));
        total += static_cast<double>(samples[i]) * wave;
        wave *= step;
    }
    return 2 * std::norm(total / static_cast<double>(samples.size()));
}
// Everything below 20 kHz that is not a harmonic of a tone at a whole number of hertz, relative to the harmonics.
double aliasing(const DeviceState& state, int frequency, double level) {
    constexpr int rate = 48'000;
    const auto result = run(state, rate, {sine(rate, frequency, level, 1.5)});
    const auto last = std::span<const float>(result.left).last(rate);
    double harmonics = 0, rest = 0;
    std::map<int, bool> seen;
    for (int k = 1; k < 300; ++k) {
        const auto folded = (k * frequency) % rate, heard = std::min(folded, rate - folded);
        if (heard >= 20'000 || heard < 20 || std::exchange(seen[heard], true)) continue;
        (heard % frequency == 0 ? harmonics : rest) += power(last, heard, rate);
    }
    return 10 * std::log10(rest / harmonics);
}
// Pink noise from 20 Hz to 20 kHz: tones with the same power in every part of an octave, a whole number of cycles per second.
Signal pink(unsigned rate, double level, unsigned seed) {
    std::minstd_rand random(seed);
    std::vector<double> total(rate);
    double last = 20, squares = 0;
    for (double place = 21; place < 20'000; place *= 1.025) {
        const auto frequency = std::round(place);
        if (frequency <= last) continue;
        const auto size = std::sqrt(std::log(frequency / last)), phase = static_cast<double>(random() % 10'000) / 10'000 * 2 * pi;
        auto wave = std::polar(size, phase);
        const auto step = std::polar(1., 2 * pi * frequency / rate);
        for (auto& x : total) { x += wave.imag(); wave *= step; }
        squares += size * size / 2;
        last = frequency;
    }
    Signal out;
    for (const auto x : total) out.push_back(static_cast<float>(x * std::pow(10, level / 20) / std::sqrt(squares)));
    return out;
}
std::array<double, 2> static_output(const DeviceState& state, double level) {
    const std::vector<DeviceParameter> arguments{{"level", level}};
    const auto result = run_query(provider(), provider_operation(provider(), "static-curve"), {state, {}, arguments});
    return {std::get<double>(result[0].value), std::get<double>(result[1].value)};
}
double expected_curve(std::int32_t style, double hardness, double bias, double x) {
    const auto shape = [&](double v) {
        if (style != fold) return (1 - hardness) * std::tanh(v) + hardness * std::clamp(v, -1., 1.);
        return 2 / pi * std::asin(std::sin(pi / 2 * v)); // The triangle, written another way.
    };
    return shape(x + 1.5 * bias) - shape(1.5 * bias);
}
} // namespace

TEST_CASE("Distortion curves follow the published formulas", "[audio][distortion]") {
    constexpr unsigned rate = 16'000;
    for (const auto style : {clip, fold})
        for (const auto hardness : {0., 25., 60., 100.})
            for (const auto bias : {-100., -30., 0., 50., 100.}) {
                if (style == fold && hardness > 0) continue; // It has no effect there.
                const auto state = settings({{"style", style}, {"hardness", hardness}, {"bias", bias}, {"drive", 15.}, {"auto-level", false},
                                             {"oversampling", std::int32_t{2}}});
                INFO("style " << style << " hardness " << hardness << " bias " << bias);
                for (const auto level : {-60., -20., -9., 0.}) {
                    const auto x = std::pow(10, (level + 15) / 20);
                    const auto both = static_output(state, level);
                    CHECK_THAT(both[0], WithinAbs(expected_curve(style, hardness / 100, bias / 100, x), 1e-5));
                    CHECK_THAT(both[1], WithinAbs(expected_curve(style, hardness / 100, bias / 100, -x), 1e-5));
                }
                // A slow tone traces the curve. The constant part is removed, so both sides are compared without their mean.
                const auto input = sine(rate, 40, -8, 3);
                const auto result = run(state, rate, {input});
                double wanted_mean = 0, mean = 0, worst = 0, largest = 0;
                std::vector<double> wanted;
                const auto from = input.size() - 1'600 - result.latency;
                for (std::size_t i = from; i < from + 1'600; ++i) {
                    wanted.push_back(expected_curve(style, hardness / 100, bias / 100, input[i] * std::pow(10, 15. / 20)));
                    wanted_mean += wanted.back() / 1'600;
                    mean += result.left[i + result.latency] / 1'600.;
                }
                CHECK_THAT(mean, WithinAbs(0, 1e-4)); // -80 dBFS
                for (std::size_t i = 0; i < wanted.size(); ++i) {
                    worst = std::max(worst, std::abs(result.left[from + i + result.latency] - mean - wanted[i] + wanted_mean));
                    largest = std::max(largest, std::abs(wanted[i]));
                }
                CHECK(worst < .0116 * largest + .001); // 0.1 dB
            }
}

TEST_CASE("Distortion keeps aliasing low", "[audio][distortion]") {
    const auto hard = [](std::int32_t factor) {
        return settings({{"hardness", 100.}, {"drive", 48.}, {"oversampling", factor}});
    };
    CHECK(aliasing(hard(1), 4'999, -6) < -45);
    CHECK(aliasing(hard(2), 4'999, -6) < -58);
    CHECK(aliasing(settings({{"style", high_gain}, {"hardness", 50.}, {"drive", 60.}}), 4'999, -6) < -55);
    CHECK(aliasing(settings({{"style", std::int32_t{1}}, {"drive", 60.}}), 4'999, -6) < -44);
    // The worst tone of a sweep.
    double worst = -200;
    for (const auto frequency : {997, 2'999, 7'001, 9'973}) worst = std::max(worst, aliasing(hard(2), frequency, -6));
    INFO("worst " << worst);
    CHECK(worst < -52);
}

TEST_CASE("Distortion keeps clean lows and the mix in phase", "[audio][distortion]") {
    // A hard curve is a straight line for a quiet sound, so only the paths remain.
    for (const auto rate : {44'100u, 96'000u})
        for (std::int32_t factor = 0; factor < (rate == 44'100 ? 3 : 1); ++factor) {
            const auto input = sum(sum(sine(rate, 60, -24, 2), sine(rate, 440, -24, 2)), sine(rate, 9'000, -26, 2));
            const auto line = [&](std::vector<DeviceParameter> more) {
                more.insert(more.end(), {{"hardness", 100.}, {"drive", 0.}, {"auto-level", false}, {"oversampling", factor}});
                return run(settings(more), rate, {input});
            };
            const auto plain = line({});
            INFO("rate " << rate << " factor " << factor);
            const auto rest = [&](const Run& result) { return std::span<const float>(result.left).last(rate / 2); };
            CHECK(db(difference(rest(plain), std::span<const float>(input).subspan(input.size() - rate / 2 - plain.latency, rate / 2))) < -80);
            for (const auto split : {25., 120., 1'000.})
                for (const auto focus : {-12., 0., 5.}) CHECK(db(difference(rest(line({{"low-split", split}, {"focus", focus}})), rest(plain))) < -100);
            CHECK(db(difference(rest(line({{"mix", 50.}, {"low-split", 300.}, {"focus", 12.}})), rest(plain))) < -100);
            CHECK(db(difference(rest(line({{"mix", 0.}})), rest(plain))) < -100);
        }
}

TEST_CASE("Distortion treble is flat at every oversampling", "[audio][distortion]") {
    for (const auto rate : {44'100u, 48'000u, 192'000u})
        for (std::int32_t factor = 0; factor < 3; ++factor)
            for (const auto frequency : {1'000., 10'000., 18'000.}) {
                const auto state = settings({{"hardness", 100.}, {"drive", 0.}, {"auto-level", false}, {"oversampling", factor}});
                const auto result = run(state, rate, {sine(rate, frequency, -12, .5)});
                INFO("rate " << rate << " factor " << factor << " frequency " << frequency);
                CHECK_THAT(db(rms(std::span<const float>(result.left).last(rate / 10))), WithinAbs(-15.01, .05));
            }
}

TEST_CASE("Automatic level holds the reference at any drive and never follows the sound", "[audio][distortion]") {
    constexpr unsigned rate = 48'000;
    const auto noise = pink(rate, -18, 7);
    auto twice = noise;
    twice.insert(twice.end(), noise.begin(), noise.end());
    for (std::int32_t style = 0; style < styles; ++style)
        for (const auto drive : {0., 13., 33., 60.}) {
            const auto result = run(settings({{"style", style}, {"drive", drive}}), rate, {twice});
            INFO("style " << style << " drive " << drive);
            CHECK_THAT(db(rms(std::span<const float>(result.left).last(rate))), WithinAbs(-18, 1));
        }
    // The same quiet tone before and right after a loud hit.
    auto input = sine(rate, 1'000, -40, 1);
    for (std::size_t i = 24'000; i < 24'480; ++i) input[i] = i % 48 < 24 ? 1.f : -1.f;
    const auto result = run(settings({{"drive", 24.}}), rate, {input});
    const auto level = [&](std::size_t at) { return db(rms(std::span<const float>(result.left).subspan(at, 480))); };
    CHECK_THAT(level(24'720), WithinAbs(level(22'000), .1));
}

TEST_CASE("Distortion drive follows its key", "[audio][distortion]") {
    constexpr unsigned rate = 48'000;
    const auto used = [](const Run& result) { return static_cast<double>((*result.effect->readings()->read(result.effect->readings()->written() - 1))[2]); };
    const auto input = sine(rate, 100, -24, 1);
    // 6 dB over the threshold is half of the way.
    CHECK_THAT(used(run(settings({{"drive", 20.}, {"react", 12.}, {"react-threshold", -30.}}), rate, {input})), WithinAbs(26, .5));
    CHECK_THAT(used(run(settings({{"drive", 20.}, {"react", -12.}, {"react-threshold", -30.}}), rate, {input})), WithinAbs(14, .5));
    const auto state = settings({{"drive", 20.}, {"react", -24.}, {"react-threshold", -30.}});
    CHECK_THAT(used(run(state, rate, {input, {}, sine(rate, 55, -21, 1)})), WithinAbs(2, .5));
    CHECK_THAT(used(run(state, rate, {input, {}, Signal(rate)})), WithinAbs(20, .01));
    CHECK_THAT(used(run(settings({{"drive", 50.}, {"react", 24.}, {"react-threshold", -60.}}), rate, {input})), WithinAbs(60, .01)); // The range ends.

    // A key that starts at one frame changes the sound of the same frame.
    for (std::int32_t factor = 0; factor < 3; ++factor) {
        const auto fast = settings({{"drive", 6.}, {"react", 24.}, {"react-threshold", -40.}, {"react-attack", .1}, {"auto-level", false}, {"oversampling", factor}});
        const Signal steady = sine(rate, 1'000, -40, .5);
        Signal key(steady.size());
        constexpr std::size_t start = 12'000;
        std::fill(key.begin() + start, key.end(), .5f);
        const auto keyed = run(fast, rate, {steady, {}, key}), quiet = run(fast, rate, {steady, {}, Signal(steady.size())});
        const auto change = [&](std::size_t from, std::size_t to) {
            return difference(std::span<const float>(keyed.left).subspan(from, to - from), std::span<const float>(quiet.left).subspan(from, to - from));
        };
        const auto moment = start + keyed.latency;
        INFO("factor " << factor);
        CHECK(change(0, moment - 3) < .01 * change(moment, moment + 200));
        CHECK(change(moment, moment + 14) > .1 * change(moment, moment + 200));
    }
}

TEST_CASE("Distortion leaves no constant part", "[audio][distortion]") {
    constexpr unsigned rate = 48'000;
    for (std::int32_t style = 0; style < styles; ++style)
        for (const auto bias : {-70., 40., 100.}) {
            const auto result = run(settings({{"style", style}, {"bias", bias}, {"drive", 24.}}), rate, {sine(rate, 200, -6, 3)});
            double mean = 0;
            for (const auto x : std::span<const float>(result.left).last(rate / 2)) mean += x / (rate / 2.);
            INFO("style " << style << " bias " << bias);
            CHECK(db(std::abs(mean)) < -80);
        }
}

TEST_CASE("Distortion settings move without clicks", "[audio][distortion]") {
    // A click is energy far above a low tone. The curves add harmonics there too, so a move may not pass the louder end.
    constexpr unsigned rate = 48'000;
    constexpr std::size_t start = 23'808, length = 9'600;
    const auto input = sine(rate, 80, -20, 1);
    const auto high = [](const Signal& x, std::size_t from, std::size_t to) {
        double worst = 0;
        // The fourth difference rejects 80 Hz by about 150 dB and raises the highest frequencies by 24 dB.
        for (std::size_t i = from; i < to; ++i)
            worst = std::max(worst, std::abs(x[i] - 4. * x[i - 1] + 6. * x[i - 2] - 4. * x[i - 3] + x[i - 4]) / 16);
        return worst;
    };
    const auto check = [&](const std::string& name, const Signal& x) {
        const auto before = high(x, 15'000, start), during = high(x, start, start + length + 5'000), after = high(x, start + length + 5'000, x.size());
        const auto loudest = std::max(peak(std::span<const float>(x).subspan(15'000, 5'000)), peak(std::span<const float>(x).last(5'000)));
        INFO(name << ": before " << db(before / loudest) << " during " << db(during / loudest) << " after " << db(after / loudest));
        CHECK(during < 1.5 * std::max(before, after) + 1e-3 * loudest);
    };
    const auto starting = [&](std::string_view id, const ParameterValue& value) {
        std::vector<DeviceParameter> list{{"drive", 12.}, {"hardness", 0.}, {"react-threshold", -30.}};
        std::erase_if(list, [&](const DeviceParameter& item) { return item.id == id; });
        list.push_back({std::string(id), value});
        return settings(list);
    };
    for (unsigned index = 0; index < provider().parameters.size(); ++index) {
        const auto& parameter = provider().parameters[index];
        if (parameter.kind != ParameterKind::continuous) continue;
        // A lane over the whole range in 0.2 seconds, both ways.
        for (const bool up : {true, false}) {
            Input moving{input};
            moving.lane = index;
            moving.value = [&](std::size_t frame) {
                const auto way = std::clamp((static_cast<double>(frame) - start) / length, 0., 1.);
                return std::clamp(scale_value(parameter.scale, parameter.minimum, parameter.maximum, up ? way : 1 - way), parameter.minimum, parameter.maximum);
            };
            check(std::string(parameter.id) + (up ? " up" : " down"), run(starting(parameter.id, up ? parameter.minimum : parameter.maximum), rate, moving).left);
        }
    }
    const auto jump = [&](const std::string& id, const ParameterValue& from, const ParameterValue& to) {
        check(id, run(starting(id, from), rate, {input, {}, {}, 256, {}, start, {{id, to}}}).left);
    };
    for (std::int32_t style = 1; style < styles; ++style) jump("style", style - 1, style);
    for (const auto& [from, to] : {std::pair{0, 1}, {1, 2}, {2, 0}}) jump("target", std::int32_t{from}, std::int32_t{to});
    jump("auto-level", true, false);
}

TEST_CASE("Distortion target leaves the other part alone", "[audio][distortion]") {
    constexpr unsigned rate = 48'000;
    const auto left = sine(rate, 300, -9, .5), right = sine(rate, 700, -9, .5);
    for (const auto target : {1, 2}) {
        const auto result = run(settings({{"target", std::int32_t{target}}, {"drive", 30.}}), rate, {left, right});
        double kept = 0, changed = 0;
        for (std::size_t i = rate / 4; i < left.size(); ++i) {
            const auto sign = target == 1 ? -1. : 1.;
            const auto j = i - result.latency;
            kept = std::max(kept, std::abs((result.left[i] + sign * result.right[i]) - (left[j] + sign * right[j])));
            changed = std::max(changed, std::abs((result.left[i] - sign * result.right[i]) - (left[j] - sign * right[j])));
        }
        CHECK(db(kept) < -110);
        CHECK(db(changed) > -20);
    }
}

TEST_CASE("Distortion output does not depend on blocks and needs no memory", "[audio][distortion]") {
    std::minstd_rand random(5);
    std::normal_distribution<float> spread(0, .3f);
    Signal left(8'000), right(8'000), key(8'000);
    for (auto* signal : {&left, &right, &key}) for (auto& x : *signal) x = spread(random);
    for (std::int32_t style = 0; style < styles; ++style) {
        const auto state = settings({{"style", style}, {"drive", 24.}, {"bias", 20.}, {"low-split", 90.}, {"focus", 4.}, {"tone", 6'000.},
                                     {"react", -9.}, {"mix", 80.}, {"oversampling", style % 3}});
        const auto reference = run(state, 48'000, {left, right, key});
        for (const std::size_t block : {1u, 7u, 64u, 100u}) {
            const auto other = run(state, 48'000, {left, right, key, block});
            INFO("style " << style << " block " << block);
            CHECK((other.left == reference.left && other.right == reference.right));
        }
    }
    const auto effect = provider().create_processor(settings({{"react", 6.}}), {48'000, 256, 2, true});
    effect->activate();
    effect->reset();
    begin_allocation_count();
    for (std::size_t at = 0; at + 256 <= left.size(); at += 256) {
        effect->deliver("drive", static_cast<double>(at) / 200);
        effect->deliver("style", static_cast<std::int32_t>(at / 1'024 % styles));
        effect->deliver("target", static_cast<std::int32_t>(at / 2'048 % 3));
        effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(left).subspan(at, 256), std::span(right).subspan(at, 256));
    }
    CHECK(end_allocation_count() == 0);
}

TEST_CASE("Distortion survives a broken sample and any setting and ends in silence", "[audio][distortion]") {
    std::minstd_rand random(6);
    for (int round = 0; round < 50; ++round) {
        auto state = devices().effect_defaults("kj.distortion");
        for (auto& entry : state.parameters) {
            const auto& descriptor = devices().effect_parameter(state, entry.id);
            const auto position = static_cast<double>(random() % 1'000) / 999;
            const auto edge = random() % 3 == 0 ? std::round(position) : position;
            if (descriptor.kind == ParameterKind::continuous)
                entry.value = std::clamp(scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, edge), descriptor.minimum, descriptor.maximum);
            else if (descriptor.kind == ParameterKind::choice) entry.value = static_cast<std::int32_t>(std::lround(position * descriptor.maximum));
            else entry.value = position > .5;
        }
        const auto rate = round % 5 ? 44'100u : 192'000u;
        auto input = sine(rate, 40 + 200 * round, 6, .1);
        input[1'000] = std::numeric_limits<float>::quiet_NaN();
        input[2'000] = std::numeric_limits<float>::infinity();
        input.resize(input.size() + rate * 3 / 2);
        const auto result = run(state, rate, {input});
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x) && std::abs(x) < 1e6f; }));
        INFO("round " << round);
        CHECK(peak(std::span<const float>(result.left).last(1'000)) < 1e-3);
    }
}

TEST_CASE("Distortion reports its exact latency at every rate", "[audio][distortion]") {
    for (const auto rate : {44'100u, 48'000u, 88'200u, 96'000u, 176'400u, 192'000u})
        for (std::int32_t factor = 0; factor < 3; ++factor) {
            Signal click(1'000);
            click[500] = .25f;
            const auto result = run(settings({{"hardness", 100.}, {"drive", 0.}, {"auto-level", false}, {"oversampling", factor}}), rate, {click});
            const auto top = std::ranges::max_element(result.left) - result.left.begin();
            CHECK(static_cast<std::size_t>(top) == 500 + result.latency);
            // The delay has no fraction, so the samples around the peak mirror each other.
            CHECK_THAT(result.left[static_cast<std::size_t>(top) - 1], WithinAbs(result.left[static_cast<std::size_t>(top) + 1], 1e-5));
        }
}

TEST_CASE("Distortion listening controls and readings", "[audio][distortion]") {
    constexpr unsigned rate = 48'000;
    const auto input = sine(rate, 1'000, -12, 3);
    const auto state = settings({{"drive", 0.}, {"hardness", 100.}, {"auto-level", false}, {"output", 9.}});
    const auto level = [&](const Run& result) { return db(peak(std::span<const float>(result.left).last(rate / 10))); };
    const auto normal = run(state, rate, {input});
    CHECK_THAT(level(normal), WithinAbs(-3, .05));
    CHECK_THAT(level(run(state, rate, {input, {}, {}, 256, {{"listen", std::int32_t{1}}}})), WithinAbs(-12 + db(std::pow(10, .45) - 1), .05));
    CHECK_THAT(level(run(state, rate, {input, {}, sine(rate, 500, -20, 3), 256, {{"listen", std::int32_t{2}}}})), WithinAbs(-20, .01));
    CHECK_THAT(level(run(state, rate, {input, {}, {}, 256, {{"equal-loudness", true}}})), WithinAbs(-12, .3));
    const auto* feed = normal.effect->readings();
    REQUIRE(feed);
    CHECK(feed->written() == 300);
    const auto last = feed->read(299);
    REQUIRE(last);
    CHECK_THAT((*last)[0], WithinAbs(-12, .05));
    CHECK_THAT((*last)[1], WithinAbs(-12, .05));
    CHECK((*last)[2] == 0.f);
    CHECK_THAT((*last)[3], WithinAbs(-3, .05));
}

TEST_CASE("Distortion opens settings of the earlier schemas", "[persistence][distortion]") {
    const auto& catalog = devices();
    const auto open = [&](std::int32_t curve) {
        return catalog.effective_effect({"kj.distortion", 2, {{"curve", curve}, {"drive", 20.}, {"output", -6.}, {"tone", 5'000.}}});
    };
    const auto value = [](const DeviceState& state, std::string_view id) { return *device_value(state, id); };
    for (const std::int32_t curve : {0, 1, 2}) {
        const auto opened = open(curve);
        CHECK(opened.schema == 3);
        CHECK(opened.parameters.size() == 17);
        CHECK((value(opened, "drive") == ParameterValue{20.} && value(opened, "output") == ParameterValue{-6.} && value(opened, "tone") == ParameterValue{5'000.}));
        CHECK(value(opened, "style") == ParameterValue{curve == 2 ? fold : clip});
        if (curve < 2) CHECK(value(opened, "hardness") == ParameterValue{curve ? 100. : 0.});
        CHECK((value(opened, "auto-level") == ParameterValue{false} && value(opened, "oversampling") == ParameterValue{std::int32_t{1}}));
        CHECK((value(opened, "mix") == ParameterValue{100.} && value(opened, "react") == ParameterValue{0.} && value(opened, "low-split") == ParameterValue{20.}));
    }
    const auto first = catalog.effective_effect({"kj.distortion", 1, {{"curve", std::int32_t{1}}, {"drive", .5}}});
    CHECK((value(first, "drive") == ParameterValue{18.} && value(first, "hardness") == ParameterValue{100.}));
    CHECK(catalog.effective_automation({"kj.distortion", 1, {}}, "drive", 500'000) == 18'000);
    CHECK(catalog.effective_automation({"kj.distortion", 2, {}}, "tone", 5'000'000) == 5'000'000);
}
