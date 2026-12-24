// MIX-007 (#175): the native multiband dynamics against its specification.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/devices.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <complex>
#include <functional>
#include <limits>
#include <numbers>
#include <random>

// Defined with the replaced operator new in wave_synth_engine.cpp.
void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;
using Signal = std::vector<float>;
using Changes = std::vector<DeviceParameter>;

constexpr double pi = std::numbers::pi;
constexpr std::int32_t external = 1, mid = 1, side = 2;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
const InstrumentProvider& provider(std::string_view type = "kj.multiband") { return *devices().processor_effect(type); }
DeviceState changed(DeviceState state, const Changes& changes) {
    for (const auto& change : changes) {
        const auto found = std::ranges::find(state.parameters, change.id, &DeviceParameter::id);
        INFO(change.id);
        REQUIRE(found != state.parameters.end());
        REQUIRE(found->value.index() == change.value.index());
        found->value = change.value;
    }
    return devices().effective_effect(state);
}
DeviceState settings(const Changes& changes, std::string_view type = "kj.multiband") { return changed(devices().effect_defaults(type), changes); }
Changes operator+(Changes first, const Changes& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}
// One band over the whole spectrum.
const Changes whole{{"b1-low", 10.}, {"b1-high", 30'000.}};
// Neighboring bands with these edges and without dynamics.
Changes neighbors(std::initializer_list<double> edges) {
    Changes result;
    for (std::size_t b = 0; b + 1 < edges.size(); ++b) {
        const auto name = "b" + std::to_string(b + 1) + "-";
        result = result + Changes{{name + "on", true}, {name + "low", edges.begin()[b]}, {name + "high", edges.begin()[b + 1]}, {name + "above-range", 0.}};
    }
    return result;
}

struct Run {
    std::unique_ptr<RetainedProcessor> effect;
    unsigned latency{};
    Signal left, right;
};
struct Input {
    Signal left, right{}, key{};
    std::size_t block{256};
    Changes delivered{};
    // Called before each block, with its first frame.
    std::function<void(RetainedProcessor&, std::size_t)> before{};
    // A lane for one parameter: its value at a frame, sent every 32 frames.
    std::string lane{};
    std::function<double(std::size_t)> value{};
};
Run run(const DeviceState& state, unsigned rate, const Input& input) {
    const auto& device = provider(state.type);
    Run result{device.create_processor(state, {rate, 256, 2, true}), 0, input.left, input.right.empty() ? input.left : input.right};
    result.latency = result.effect->activate().latency;
    result.effect->reset();
    for (const auto& [id, value] : input.delivered) REQUIRE(result.effect->deliver(id, value));
    const auto index = std::ranges::find(device.parameters, input.lane, &ParameterDescriptor::id) - device.parameters.begin();
    std::vector<ProcessorParameter> points;
    for (std::size_t at = 0; at < result.left.size(); at += input.block) {
        const auto count = std::min(input.block, result.left.size() - at);
        if (input.before) input.before(*result.effect, at);
        ProcessorContext context{at, {}, 120'000, 4, 4, false};
        points.clear();
        if (input.value)
            for (std::size_t i = 0; i < count; ++i)
                if ((at + i) % parameter_point_frames == 0) points.push_back({static_cast<unsigned>(i), static_cast<unsigned>(index), input.value(at + i)});
        context.parameters = points;
        if (!input.key.empty()) context.key_left = context.key_right = std::span(input.key).subspan(at, count);
        result.effect->process(context, {}, std::span(result.left).subspan(at, count), std::span(result.right).subspan(at, count));
    }
    return result;
}

double db(double value) { return 20 * std::log10(value); }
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
    for (auto& x : out) x = spread(random);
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
// The gain of a tone in the second half of a run, in decibels.
double gain_of(const DeviceState& state, double frequency, double level, unsigned rate = 48'000, double seconds = 1) {
    const auto result = run(state, rate, {sine(rate, frequency, level, seconds)});
    return db(std::abs(tone(std::span<const float>(result.left).last(result.left.size() / 2), frequency, rate))) - level;
}
double worst(std::span<const float> a, std::span<const float> b) {
    double result = 0;
    for (std::size_t i = 0; i < a.size(); ++i) result = std::max(result, std::abs(static_cast<double>(a[i]) - b[i]));
    return result;
}
std::vector<DeviceParameter> ask(const DeviceState& state, std::string_view operation, const Changes& arguments) {
    return run_query(provider(), provider_operation(provider(), operation), {state, {}, arguments});
}
DeviceState perform(const DeviceState& state, std::string_view operation, const Changes& arguments) {
    return run_mutation(provider(), provider_operation(provider(), operation), {state, {}, arguments});
}
double value(const DeviceState& state, std::string_view id) {
    return std::visit([](auto item) { return static_cast<double>(item); }, *device_value(state, id));
}
} // namespace

TEST_CASE("Multiband bands at 0 dB leave the sound untouched", "[audio][multiband]") {
    const auto input = noise(24'000, 1), other = noise(24'000, 2);
    for (const std::int32_t slope : {0, 1, 2})
        for (const std::int32_t target : {0, 1, 2}) {
            auto changes = neighbors({10, 100, 300, 1'000, 3'000, 8'000, 30'000}) + Changes{{"slope", slope}};
            for (int b = 1; b <= 6; ++b) changes.push_back({"b" + std::to_string(b) + "-target", target});
            const auto result = run(settings(changes), 48'000, {input, other});
            CHECK(result.latency == 0);
            CHECK(worst(result.left, input) < 1e-6); // -120 dBFS
            CHECK(worst(result.right, other) < 1e-6);
        }
    // Gaps pass, a mix of 0 % changes nothing, and look-ahead is an exact delay.
    const auto idle = run(settings({{"b1-on", false}}), 48'000, {input});
    CHECK((idle.left == input));
    const auto dry = run(settings({{"mix", 0.}, {"b1-output", 12.}, {"b1-above-threshold", -60.}, {"b1-below-threshold", -60.}}), 48'000, {input});
    CHECK((dry.left == input));
    constexpr std::array expected{0u, 48u, 96u, 240u, 480u, 960u};
    for (std::int32_t choice = 0; choice < 6; ++choice) {
        const auto late = run(settings({{"b1-on", false}, {"lookahead", choice}}), 48'000, {input});
        CHECK(late.latency == expected[static_cast<std::size_t>(choice)]);
        CHECK(std::equal(late.left.begin() + late.latency, late.left.end(), input.begin()));
    }
}

TEST_CASE("Multiband static gains match the calculated response", "[audio][multiband]") {
    constexpr std::array gains{-9., 6., -3., 12., -14., 5.};
    constexpr std::array edges{100., 300., 1'000., 3'000., 8'000.};
    for (const unsigned rate : {44'100u, 48'000u, 192'000u})
        for (const std::int32_t slope : {0, 1, 2}) {
            auto changes = neighbors({10, 100, 300, 1'000, 3'000, 8'000, 30'000}) + Changes{{"slope", slope}};
            for (std::size_t b = 0; b < 6; ++b) changes.push_back({"b" + std::to_string(b + 1) + "-output", gains[b]});
            const auto state = settings(changes);
            const auto order = 2 << slope;
            const auto result_at = [&](double frequency) {
                // The formula of the specification, with frequencies as the bilinear transform places them.
                const auto place = [&](double f) { return std::tan(pi * f / rate); };
                auto total = std::polar(std::pow(10, gains[0] / 20), 0.);
                for (std::size_t e = 0; e < edges.size(); ++e)
                    for (const auto gain : {-gains[e], gains[e + 1]}) { // The end of one band and the start of the next.
                        const auto r = std::pow(10, gain / 20 / (2. * order));
                        const std::complex<double> s{0, place(frequency) / place(edges[e])};
                        for (int i = 0; i < order / 2; ++i) {
                            const auto c = 2 * std::sin(pi * (2 * i + 1) / (2. * order));
                            total *= ((s * r) * (s * r) + c * r * s + 1.) / ((s / r) * (s / r) + c / r * s + 1.);
                        }
                    }
                return db(std::abs(total));
            };
            for (const double frequency : {40., 100., 180., 300., 550., 1'000., 1'700., 3'000., 5'000., 8'000., 13'000.}) {
                INFO("rate " << rate << " slope " << slope << " at " << frequency);
                CHECK_THAT(gain_of(state, frequency, -30, rate, .5), WithinAbs(result_at(frequency), .1));
            }
        }
    // Neighbors with the same gain are one wide band.
    const auto input = noise(48'000, 3, .1f);
    const auto wide = run(settings({{"b1-low", 200.}, {"b1-high", 4'000.}, {"b1-above-range", 0.}, {"b1-output", -9.}}), 48'000, {input});
    const auto split = run(settings(neighbors({200, 900, 4'000}) + Changes{{"b1-output", -9.}, {"b2-output", -9.}}), 48'000, {input});
    CHECK(worst(wide.left, split.left) < 1e-5); // -100 dBFS
    CHECK(worst(wide.left, input) > .01);
}

TEST_CASE("Multiband dynamics follow the published curve in all four directions", "[audio][multiband]") {
    struct Case { double above, above_ratio, below, below_ratio, knee; };
    for (const auto& [above, above_ratio, below, below_ratio, knee] :
         {Case{-30, 3, 0, 1, 0}, Case{12, 2, 0, 1, 0}, Case{0, 1, 20, 2, 0}, Case{0, 1, -20, 2, 0}, Case{-12, 100, 9, 4, 24}, Case{6, 1.5, -10, 1.5, 40}}) {
        const auto state = settings(whole + Changes{{"b1-above-threshold", -24.}, {"b1-above-range", above}, {"b1-above-ratio", above_ratio},
                                                    {"b1-below-threshold", -40.}, {"b1-below-range", below}, {"b1-below-ratio", below_ratio}, {"knee", knee}});
        for (const double level : {-59., -50., -42., -40., -36., -30., -25., -24., -20., -12., -3.}) {
            const auto change = [&](double over, double range, double slope) {
                double past = std::max(over, 0.);
                if (knee > 0 && std::abs(over) < knee / 2) past = std::pow(over + knee / 2, 2) / (2 * knee);
                return std::copysign(std::min(past * slope, std::abs(range)), range);
            };
            const auto expected = change(level + 24, above, above < 0 ? 1 - 1 / above_ratio : above_ratio - 1) +
                                  change(-40 - level, below, below > 0 ? 1 - 1 / below_ratio : below_ratio - 1);
            INFO("above " << above << " below " << below << " level " << level);
            CHECK_THAT(gain_of(state, 1'000, level, 48'000, 3), WithinAbs(expected, .1));
            const auto answer = ask(state, "band-curve", {{"band", std::int32_t{1}}, {"level", level}});
            CHECK_THAT(std::get<double>(answer[0].value), WithinAbs(level + expected, 1e-9));
            CHECK_THAT(std::get<double>(answer[2].value), WithinAbs(expected, 1e-9));
        }
    }
    // Upward compression leaves noise alone.
    const auto lifted = settings(whole + Changes{{"b1-above-range", 0.}, {"b1-below-threshold", -30.}, {"b1-below-range", 30.}, {"b1-below-ratio", 10.}});
    CHECK(gain_of(lifted, 1'000, -50, 48'000, 3) > 17);
    CHECK_THAT(gain_of(lifted, 1'000, -85, 48'000, 3), WithinAbs(0, .01));
    // A mix of 200 % doubles a change, and a band changes only its region.
    const auto harder = settings({{"b1-above-threshold", -30.}, {"knee", 0.}, {"mix", 200.}, {"b1-above-ratio", 2.}, {"b1-above-range", -5.}, {"slope", std::int32_t{2}}});
    CHECK_THAT(gain_of(harder, 490, -10), WithinAbs(-10, .1));
    CHECK_THAT(gain_of(harder, 30, -10), WithinAbs(0, .1));
    CHECK_THAT(gain_of(harder, 10'000, -10), WithinAbs(0, .1));
}

TEST_CASE("One full multiband band compresses like the compressor", "[audio][multiband]") {
    for (const double ratio : {2., 4., 20.})
        for (const double knee : {0., 12.})
            for (const double level : {-28., -18., -9., -1.}) {
                const auto band = settings(whole + Changes{{"b1-above-threshold", -20.}, {"b1-above-range", -30.}, {"b1-above-ratio", ratio}, {"knee", knee},
                                                           {"b1-attack", 5.}, {"b1-release", 400.}});
                const auto wide = settings({{"threshold", -20.}, {"ratio", ratio}, {"knee", knee}, {"attack", 5.}, {"release", 400.}, {"auto-release", false}},
                                           "kj.compressor");
                INFO("ratio " << ratio << " knee " << knee << " level " << level);
                CHECK_THAT(gain_of(band, 1'000, level, 48'000, 3), WithinAbs(gain_of(wide, 1'000, level, 48'000, 3), .1));
            }
}

TEST_CASE("Multiband times are one time constant at every rate", "[audio][multiband]") {
    for (const unsigned rate : {44'100u, 48'000u, 96'000u, 192'000u})
        for (const auto& [attack, release] : {std::pair{20., 200.}, {100., 1'000.}}) {
            // A constant input shows the gain. The key steps up for one second.
            const Signal input(rate * 3, .1f);
            auto key = sine(rate, 5'000, -100, 3);
            const auto burst = sine(rate, 5'000, -4, 1);
            std::ranges::copy(burst, key.begin() + rate / 2);
            const auto state = settings({{"b1-low", 10.}, {"b1-high", 30'000.}, {"b1-above-threshold", -24.}, {"b1-above-range", -12.}, {"b1-above-ratio", 100.},
                                         {"knee", 0.}, {"b1-attack", attack}, {"b1-release", release}, {"b1-key", external}});
            const auto result = run(state, rate, {input, {}, key});
            const auto crossing = [&](std::size_t from, double change) {
                auto at = from;
                const bool falls = change < db(result.left[from] / .1);
                while (at < result.left.size() && (db(result.left[at] / .1) > change) == falls) ++at;
                return 1000. * static_cast<double>(at - from) / rate;
            };
            INFO("rate " << rate << " attack " << attack);
            const auto part = 1 - std::exp(-1.);
            CHECK_THAT(crossing(rate / 2, -12 * part), WithinAbs(attack, .05 * attack + .7));
            // The release passes the attack too, as in the compressor, and starts up to one held wave later.
            const auto recovery = crossing(rate / 2 + rate, -12 * (1 - part));
            CHECK(recovery > release);
            CHECK(recovery < release + 1.2 * attack + 5);
        }
}

TEST_CASE("Multiband keeps a bass tone clean", "[audio][multiband]") {
    constexpr unsigned rate = 48'000;
    const auto input = sine(rate, 60, -10, 3);
    for (const auto& [attack, release] : {std::pair{10., 120.}, {1., 20.}, {.1, 1.}})
        for (const auto& place : {whole, Changes{{"b1-low", 20.}, {"b1-high", 300.}}}) {
            const auto result = run(settings(place + Changes{{"b1-above-threshold", -19.}, {"knee", 0.}, {"b1-attack", attack}, {"b1-release", release}}), rate, {input});
            const auto part = std::span<const float>(result.left).last(rate);
            const auto base = std::norm(tone(part, 60, rate));
            CHECK_THAT(10 * std::log10(base), WithinAbs(-16, .1)); // 6 dB of reduction.
            double harmonics = 0;
            for (int k = 2; k <= 40; ++k) harmonics += std::norm(tone(part, 60 * k, rate));
            CHECK(10 * std::log10(harmonics / base) < -60);
        }
}

TEST_CASE("Multiband filters move without steps", "[audio][multiband]") {
    constexpr unsigned rate = 48'000;
    // The largest bend of the wave between neighboring samples. A smooth gain on a slow sine bends little.
    const auto bend = [](std::span<const float> x) {
        double result = 0;
        for (std::size_t i = 2; i < x.size(); ++i) result = std::max(result, std::abs(static_cast<double>(x[i]) - 2. * x[i - 1] + x[i - 2]));
        return result;
    };
    const auto input = sine(rate, 100, -6, 2);
    // 12 dB in about a millisecond, ten times per second. A step of 12 dB on this sine would bend it by up to 0.37.
    auto key = sine(rate, 1'000, -6, 2);
    for (std::size_t i = 0; i < key.size(); ++i) if ((i / 2'400) % 2) key[i] = 0;
    const Changes fast{{"b1-above-threshold", -30.}, {"b1-above-ratio", 100.}, {"b1-attack", 1.}, {"b1-release", 1.}, {"b1-key", external}};
    for (const std::int32_t slope : {0, 1, 2}) {
        const auto moved = run(settings(Changes{{"b1-low", 50.}, {"b1-high", 5'000.}, {"slope", slope}} + fast), rate, {input, {}, key});
        CHECK(worst(moved.left, input) > .3);
        CHECK(bend(std::span<const float>(moved.left).subspan(2'400)) < .006);
    }
    // Edges, thresholds and gains on lanes that jump between their limits.
    for (const auto& [lane, from, to] : {std::tuple{"b1-low", 20., 1'900.}, {"b1-high", 130., 30'000.}, {"b1-output", -30., 30.}, {"b1-above-range", -30., 30.}}) {
        const auto jumped = run(settings({{"b1-output", 12.}, {"b1-above-threshold", -20.}}), rate,
                                {noise(96'000, 4, .1f), {}, {}, 256, {}, {}, lane, [&](std::size_t frame) { return (frame / 3'200) % 2 ? from : to; }});
        INFO(lane);
        CHECK(std::ranges::all_of(jumped.left, [](float x) { return std::isfinite(x) && std::abs(x) < 200; }));
    }
    const auto swept = run(settings({{"b1-output", 12.}, {"b1-above-range", 0.}}), rate,
                           {input, {}, {}, 256, {}, {}, "b1-low", [](std::size_t frame) { return (frame / 9'600) % 2 ? 20. : 1'000.; }});
    CHECK(bend(std::span<const float>(swept.left).subspan(2'000)) < .012);
    // Switching a band and changing its target enter and leave from 0 dB.
    for (const auto& [id, first, second] : {std::tuple<std::string, ParameterValue, ParameterValue>{"b1-on", false, true}, {"b1-target", mid, std::int32_t{0}}}) {
        const auto switched = run(settings({{"b1-low", 50.}, {"b1-output", 12.}, {"b1-above-range", 0.}}), rate,
                                  {input, {}, {}, 256, {}, [&](RetainedProcessor& effect, std::size_t at) {
                                       if (at % 9'728 == 0) REQUIRE(effect.deliver(id, at / 9'728 % 2 ? second : first));
                                   }});
        INFO(id);
        CHECK(bend(std::span<const float>(switched.left).subspan(2'000)) < .012);
    }
}

TEST_CASE("Multiband keys are filtered and stay aligned", "[audio][multiband]") {
    constexpr unsigned rate = 48'000;
    const Signal input(rate, .1f);
    Signal key(rate);
    const auto burst = sine(rate, 1'000, 0, .1);
    std::ranges::copy(burst, key.begin() + 20'000);
    const Changes ducking{{"b1-above-ratio", 100.}, {"b1-attack", .1}, {"b1-key", external}, {"knee", 0.}, {"b1-low", 10.}, {"b1-high", 30'000.}};
    std::vector<double> starts;
    for (const std::int32_t ahead : {0, 4}) {
        const auto result = run(settings(ducking + Changes{{"lookahead", ahead}}), rate, {input, {}, key});
        std::size_t start = result.latency + 100;
        while (std::abs(result.left[start] - .1f) < .01f) ++start;
        starts.push_back(static_cast<double>(start) - result.latency);
    }
    CHECK(starts[0] > 20'000);
    CHECK(starts[0] < 20'000 + 72); // At most 1.5 ms after the hit.
    CHECK_THAT(starts[1], WithinAbs(starts[0] - 480, 16));
    // Without the external choice the band hears its input, and a key outside its edges does nothing.
    const auto music = sine(rate, 500, -40, 1);
    const auto deaf = run(settings({{"b1-key", std::int32_t{0}}}), rate, {music, {}, sine(rate, 500, 0, 1)});
    CHECK(worst(deaf.left, music) < 1e-6);
    const auto outside = run(settings({{"b1-key", external}, {"slope", std::int32_t{2}}}), rate, {music, {}, sine(rate, 30, 0, 1)});
    CHECK(worst(std::span(outside.left).last(rate / 2), std::span(music).last(rate / 2)) < 1e-4);
    const auto inside = run(settings({{"b1-key", external}}), rate, {music, {}, sine(rate, 500, 0, 1)});
    CHECK_THAT(db(std::abs(tone(std::span<const float>(inside.left).last(rate / 2), 500, rate))), WithinAbs(-52, .2));
}

TEST_CASE("Multiband link and target choose what changes", "[audio][multiband]") {
    constexpr unsigned rate = 48'000;
    const auto loud = sine(rate, 500, 0, 1), quiet = sine(rate, 700, -40, 1);
    const auto levels = [&](const Changes& changes) {
        const auto result = run(settings(whole + changes), rate, {loud, quiet});
        return std::pair(db(std::abs(tone(std::span<const float>(result.left).last(rate / 2), 500, rate))),
                         db(std::abs(tone(std::span<const float>(result.right).last(rate / 2), 700, rate))));
    };
    const auto linked = levels({}), half = levels({{"link", 50.}}), alone = levels({{"link", 0.}});
    CHECK_THAT(linked.second, WithinAbs(-52, .1));
    CHECK_THAT(half.second, WithinAbs(-46, .1));
    CHECK_THAT(alone.second, WithinAbs(-40, .1));
    CHECK_THAT(alone.first, WithinAbs(-12, .1));
    auto opposite = loud;
    for (auto& x : opposite) x = -x;
    CHECK((run(settings({{"b1-target", side}}), rate, {loud, loud}).left == loud));
    CHECK((run(settings({{"b1-target", mid}}), rate, {loud, opposite}).left == loud));
    CHECK(gain_of(settings({{"b1-target", mid}}), 500, 0) < -11);
}

TEST_CASE("Multiband output does not depend on blocks and needs no memory", "[audio][multiband]") {
    auto left = noise(20'000, 5), right = noise(20'000, 6), key = noise(20'000, 7);
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto swell = static_cast<float>(1 + std::sin(static_cast<double>(i) / 2'000)) / 2;
        for (auto* line : {&left, &right, &key}) (*line)[i] *= swell;
    }
    auto changes = neighbors({10, 100, 300, 1'000, 3'000, 8'000, 30'000}) + Changes{{"link", 40.}, {"lookahead", std::int32_t{1}}};
    for (int b = 1; b <= 6; ++b) {
        const auto name = "b" + std::to_string(b) + "-";
        changes = changes + Changes{{name + "above-range", b % 2 ? -12. : 6.}, {name + "below-range", b % 3 ? 8. : -8.},
                                    {name + "target", std::int32_t{b % 3}}, {name + "key", std::int32_t{b % 2}}};
    }
    for (const std::int32_t slope : {0, 1, 2}) {
        const auto state = settings(changes + Changes{{"slope", slope}});
        Input input{left, right, key};
        input.lane = "b2-output";
        input.value = [](std::size_t frame) { return static_cast<double>(frame % 640) / 64; };
        const auto reference = run(state, 48'000, input);
        for (const std::size_t block : {1u, 7u, 64u, 100u}) {
            input.block = block;
            const auto other = run(state, 48'000, input);
            INFO("slope " << slope << " block " << block);
            CHECK((other.left == reference.left && other.right == reference.right));
        }
    }
    const auto effect = provider().create_processor(settings(changes), {48'000, 256, 2, true});
    effect->activate();
    effect->reset();
    begin_allocation_count();
    for (std::size_t at = 0; at + 256 <= left.size(); at += 256) {
        effect->deliver("b1-low", 10. + static_cast<double>(at) / 500);
        effect->deliver("b4-on", at / 256 % 8 > 3);
        effect->deliver("solo", static_cast<std::int32_t>(at / 1'024 % 7));
        effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(left).subspan(at, 256), std::span(right).subspan(at, 256));
    }
    CHECK(end_allocation_count() == 0);
}

TEST_CASE("Multiband survives broken samples and any setting", "[audio][multiband]") {
    std::minstd_rand random(8);
    for (int round = 0; round < 80; ++round) {
        auto state = devices().effect_defaults("kj.multiband");
        for (auto& entry : state.parameters) {
            const auto& descriptor = devices().effect_parameter(state, entry.id);
            const auto position = std::uniform_real_distribution(0., 1.)(random);
            const auto edge = random() % 3 == 0 ? std::round(position) : position;
            if (descriptor.kind == ParameterKind::continuous)
                entry.value = std::clamp(scale_value(descriptor.scale, descriptor.minimum, descriptor.maximum, edge), descriptor.minimum, descriptor.maximum);
            else if (descriptor.kind == ParameterKind::choice) entry.value = static_cast<std::int32_t>(std::lround(position * descriptor.maximum));
            else entry.value = position > .5;
        }
        // Edges in any order are refused in a project, but a lane can still produce them.
        auto input = noise(9'600, static_cast<unsigned>(round), .5f);
        input[1'000] = std::numeric_limits<float>::quiet_NaN();
        input[2'000] = std::numeric_limits<float>::infinity();
        const auto result = run(state, round % 2 ? 44'100 : 192'000, {input, noise(9'600, 99)});
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));
        CHECK(std::ranges::all_of(result.right, [](float x) { return std::isfinite(x); }));
    }
}

TEST_CASE("Multiband listening controls and readings", "[audio][multiband]") {
    constexpr unsigned rate = 48'000;
    const auto state = settings({{"b1-above-ratio", 100.}, {"b1-below-threshold", -80.}, {"output", 3.}, {"slope", std::int32_t{2}},
                                 {"b2-on", true}, {"b2-above-range", 0.}, {"b2-output", 4.}});
    auto input = sine(rate, 500, -6, 2);
    const auto high = sine(rate, 3'500, -20, 2);
    for (std::size_t i = 0; i < input.size(); ++i) input[i] += high[i];
    const auto level = [&](const Changes& controls, double frequency) {
        const auto result = run(state, rate, {input, {}, {}, 256, controls});
        return db(std::max(1e-9, std::abs(tone(std::span<const float>(result.left).last(rate), frequency, rate))));
    };
    CHECK_THAT(level({}, 500), WithinAbs(-15, .1)); // 12 dB of reduction and 3 dB of output.
    CHECK_THAT(level({}, 3'500), WithinAbs(-13, .1));
    CHECK_THAT(level({{"solo", std::int32_t{1}}}, 500), WithinAbs(-15, .1));
    CHECK(level({{"solo", std::int32_t{1}}}, 3'500) < -45);
    CHECK(level({{"solo", std::int32_t{2}}}, 500) < -90);
    CHECK_THAT(level({{"key", std::int32_t{1}}}, 500), WithinAbs(-6, .1));
    CHECK(level({{"key", std::int32_t{1}}}, 3'500) < -55);
    CHECK_THAT(level({{"difference", true}}, 500), WithinAbs(-6 + db(1 - std::pow(10, -12. / 20)), .1));
    const auto fair = run(state, rate, {input, {}, {}, 256, {{"equal-loudness", true}}});
    double before = 0, after = 0;
    for (std::size_t i = rate; i < input.size(); ++i) {
        before += static_cast<double>(input[i]) * input[i];
        after += static_cast<double>(fair.left[i]) * fair.left[i];
    }
    CHECK_THAT(10 * std::log10(after / before), WithinAbs(0, .5));

    const auto result = run(state, rate, {input});
    const auto* feed = result.effect->readings();
    REQUIRE(feed);
    CHECK(feed->written() == 200);
    const auto last = feed->read(199);
    REQUIRE(last);
    CHECK_THAT((*last)[0], WithinAbs(-6, .1));
    CHECK_THAT((*last)[1], WithinAbs(12, .1));
    CHECK((*last)[2] == 0.f);
    CHECK_THAT((*last)[3], WithinAbs(-20, .3));
    CHECK((*last)[4] == 0.f);
    const auto* heard = result.effect->signals();
    REQUIRE((heard && heard->signals() == 2 && heard->written() == input.size()));
    Signal left(256), right(256);
    REQUIRE(heard->read(1, input.size() - 256, left, right));
    CHECK(std::equal(left.begin(), left.end(), result.left.end() - 256));
}

TEST_CASE("Multiband operations edit whole bands", "[contract][multiband]") {
    const auto start = settings({{"b1-attack", 3.}, {"b1-above-threshold", -31.}});
    const auto split = perform(start, "split-band", {{"band", std::int32_t{1}}, {"frequency", 500.}});
    CHECK((value(split, "b1-high") == 500 && value(split, "b2-low") == 500 && value(split, "b2-high") == 2'000 && value(split, "b2-on") == 1));
    CHECK((value(split, "b2-attack") == 3 && value(split, "b2-above-threshold") == -31));
    // Splitting changes no sound while both halves have the same steady gain.
    const auto moved = perform(split, "move-crossover", {{"band", std::int32_t{1}}, {"edge", std::int32_t{1}}, {"frequency", 700.}});
    CHECK((value(moved, "b1-high") == 700 && value(moved, "b2-low") == 700));
    const auto from_above = perform(moved, "move-crossover", {{"band", std::int32_t{2}}, {"edge", std::int32_t{0}}, {"frequency", 300.}});
    CHECK((value(from_above, "b1-high") == 300 && value(from_above, "b2-low") == 300));
    CHECK_THROWS_AS(perform(moved, "move-crossover", {{"band", std::int32_t{1}}, {"edge", std::int32_t{1}}, {"frequency", 100.}}), Error);
    CHECK_THROWS_AS(perform(moved, "split-band", {{"band", std::int32_t{1}}, {"frequency", 5'000.}}), Error);
    CHECK_THROWS_AS(perform(moved, "split-band", {{"band", std::int32_t{5}}, {"frequency", 60.}}), Error);
    CHECK_THROWS_AS(perform(moved, "add-band", {{"low", 1'000.}, {"high", 5'000.}}), Error);
    auto full = perform(moved, "add-band", {{"low", 2'000.}, {"high", 5'000.}});
    CHECK((value(full, "b3-on") == 1 && value(full, "b3-low") == 2'000 && value(full, "b3-attack") == 10));
    const auto removed = perform(full, "remove-band", {{"band", std::int32_t{2}}});
    CHECK((value(removed, "b2-on") == 0 && value(removed, "b1-high") == 700 && value(removed, "b3-low") == 2'000));
    for (const double place : {5'000., 7'000., 9'000.}) full = perform(full, "add-band", {{"low", place}, {"high", place + 1'000}});
    CHECK_THROWS_AS(perform(full, "add-band", {{"low", 12'000.}, {"high", 13'000.}}), Error);

    const auto tilted = perform(full, "adjust-all", {{"setting", std::int32_t{7}}, {"amount", 1.}, {"tilt", 10.}});
    CHECK((value(tilted, "b1-output") == -4 && value(tilted, "b6-output") == 6));
    const auto slower = perform(full, "adjust-all", {{"setting", std::int32_t{5}}, {"amount", 1.}, {"tilt", 0.}});
    CHECK((value(slower, "b1-attack") == 6 && value(slower, "b3-attack") == 20));
    const auto stopped = perform(full, "adjust-all", {{"setting", std::int32_t{1}}, {"amount", -80.}, {"tilt", 0.}});
    CHECK(value(stopped, "b1-above-threshold") == value(stopped, "b1-below-threshold"));
    // A narrow band with a gentle slope stays below its setting, and the answer says so.
    const auto narrow = settings({{"b1-low", 900.}, {"b1-high", 1'100.}, {"b1-output", -12.}, {"b1-above-range", 0.}, {"slope", std::int32_t{0}}});
    const auto reached = std::get<double>(ask(narrow, "band-curve", {{"band", std::int32_t{1}}, {"level", -10.}})[2].value);
    CHECK(reached > -6);
    CHECK_THAT(gain_of(narrow, std::sqrt(900. * 1'100.), -10), WithinAbs(reached, .1));

    // Random edits never leave overlapping bands or an invalid state.
    std::minstd_rand random(9);
    auto state = devices().effect_defaults("kj.multiband");
    int done = 0;
    for (int round = 0; round < 3'000; ++round) {
        const auto band = DeviceParameter{"band", static_cast<std::int32_t>(random() % 6 + 1)};
        const auto place = [&] { return 10 * std::pow(3'000., std::uniform_real_distribution(0., 1.)(random)); };
        try {
            switch (random() % 5) {
            case 0: state = perform(state, "add-band", {{"low", place()}, {"high", place()}}); break;
            case 1: if (random() % 2) state = perform(state, "remove-band", {band}); break;
            case 2: state = perform(state, "split-band", {band, {"frequency", place()}}); break;
            case 3: state = perform(state, "move-crossover", {band, {"edge", static_cast<std::int32_t>(random() % 2)}, {"frequency", place()}}); break;
            default: state = perform(state, "adjust-all", {{"setting", static_cast<std::int32_t>(random() % 8)}, {"amount", static_cast<double>(random() % 21) - 10},
                                                           {"tilt", static_cast<double>(random() % 21) - 10}}); break;
            }
            ++done;
        } catch (const Error&) {}
        for (int a = 1; a <= 6; ++a)
            for (int b = 1; b <= 6; ++b) {
                const auto first = "b" + std::to_string(a) + "-", second = "b" + std::to_string(b) + "-";
                if (a == b || !value(state, first + "on") || !value(state, second + "on") || value(state, first + "low") > value(state, second + "low")) continue;
                if (value(state, first + "high") > value(state, second + "low") * (1 + 1e-5)) FAIL("Bands overlap");
            }
    }
    CHECK(done > 1'000);
}

TEST_CASE("Multiband edits share revisions and undo", "[contract][multiband]") {
    Session session(Project{"Bands", 120'000, 1, {}}, devices());
    auto state = session.commit(0, std::array<Command, 1>{AddTrack{"A"}}).state;
    const auto track = state.project->tracks[0].id.value;
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track, "kj.multiband", 0}}).state;
    const auto slot = state.project->tracks[0].inserts[0].id;
    const auto before = state;
    const auto stored = [&](std::string_view id) { return value(devices().effective_effect(state.project->tracks[0].inserts[0].state), id); };
    state = session.commit(state.revision, std::array<Command, 1>{InvokeInsertOperation{track, slot, "split-band", "band=i:1,frequency=f:500"}}).state;
    CHECK((stored("b1-high") == 500 && stored("b2-on") == 1));
    // One batch may pass through an overlap, but may not end in one.
    CHECK_THROWS_AS(session.commit(state.revision, std::array<Command, 1>{SetInsertParameter{track, slot, "b1-high", 900.}}), Error);
    state = session.commit(state.revision, std::array<Command, 2>{SetInsertParameter{track, slot, "b1-high", 900.}, SetInsertParameter{track, slot, "b2-low", 900.}}).state;
    CHECK((stored("b1-high") == 900 && stored("b2-low") == 900));
    state = session.undo(state.revision);
    CHECK(stored("b1-high") == 500);
    state = session.undo(state.revision);
    CHECK(*state.project == *before.project);
}
