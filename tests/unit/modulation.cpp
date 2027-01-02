// MIX-015 (#334): the native chorus/flanger effect and its shared moving delay line.
#include "dsp/modulated_delay.hpp"

#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/devices.hpp>
#include <kj/persistence.hpp>
#include <kj/session.hpp>
#include <kj/timing.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <numbers>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// Defined with the replaced operator new in wave_synth_engine.cpp.
void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;
using Signal = std::vector<float>;
constexpr unsigned rate = 48'000;
constexpr double pi = std::numbers::pi;

struct Clock final : MusicalClock {
    explicit Clock(std::vector<TempoPoint> points) : index(points, 48'000) {}
    std::uint64_t frame(Tick at) const noexcept override { return index.frame(at).value; }
    Tick tick(std::uint64_t at) const noexcept override { return index.tick({at}); }
    TempoIndex index;
};

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}
const InstrumentProvider& provider() { return *devices().processor_effect("kj.modulation"); }

DeviceState configured(std::initializer_list<std::pair<std::string_view, ParameterValue>> changes) {
    auto state = devices().effect_defaults("kj.modulation");
    for (const auto& [id, value] : changes) {
        const auto found = std::ranges::find(state.parameters, id, &DeviceParameter::id);
        REQUIRE(found != state.parameters.end());
        REQUIRE(found->value.index() == value.index());
        found->value = value;
    }
    return devices().effective_effect(state);
}

struct Run {
    std::unique_ptr<RetainedProcessor> effect;
    Signal left, right;
};
Run run(const DeviceState& state, Signal input, Signal second = {}, std::size_t block = 256, const Clock* clock = nullptr,
        std::uint64_t start_frame = 0, const std::function<void(RetainedProcessor&, std::size_t)>& before = {}) {
    Run result{provider().create_processor(state, {rate, 256, 2, true}), std::move(input),
               second.empty() ? Signal(input.size()) : std::move(second)};
    if (result.right.size() != result.left.size()) result.right.resize(result.left.size());
    (void)result.effect->activate();
    result.effect->reset();
    for (std::size_t at = 0; at < result.left.size(); at += block) {
        const auto count = std::min(block, result.left.size() - at);
        if (before) before(*result.effect, at);
        const auto frame = start_frame + at;
        ProcessorContext context{frame, {}, 120'000, 4, 4, false};
        if (clock) {
            context.tick = clock->tick(frame);
            context.milli_bpm = clock->index.tempo_at(context.tick);
            context.clock = clock;
        }
        result.effect->process(context, {}, std::span(result.left).subspan(at, count), std::span(result.right).subspan(at, count));
    }
    return result;
}

Signal sine(unsigned sample_rate, double frequency, double amplitude, double seconds) {
    Signal out(static_cast<std::size_t>(sample_rate * seconds));
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<float>(amplitude * std::sin(2 * pi * frequency * static_cast<double>(i) / sample_rate));
    return out;
}
Signal noise(std::size_t frames, unsigned seed, float amplitude) {
    std::minstd_rand random(seed);
    std::uniform_real_distribution<float> spread(-amplitude, amplitude);
    Signal out(frames);
    for (auto& sample : out) sample = spread(random);
    return out;
}
double peak(std::span<const float> samples) {
    double largest = 0;
    for (const auto value : samples) largest = std::max(largest, std::abs(static_cast<double>(value)));
    return largest;
}
struct Tone {
    double amplitude{};
    double residual_db{};
};
Tone measure(std::span<const float> samples, double frequency, unsigned sample_rate = rate) {
    double cos_sum = 0, sin_sum = 0;
    const auto count = static_cast<double>(samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto phase = 2 * pi * frequency * static_cast<double>(i) / sample_rate;
        cos_sum += static_cast<double>(samples[i]) * std::cos(phase);
        sin_sum += static_cast<double>(samples[i]) * std::sin(phase);
    }
    const auto a = 2 * cos_sum / count, b = 2 * sin_sum / count;
    double residual = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto phase = 2 * pi * frequency * static_cast<double>(i) / sample_rate;
        const auto fitted = a * std::cos(phase) + b * std::sin(phase);
        const auto error = static_cast<double>(samples[i]) - fitted;
        residual += error * error;
    }
    const auto amplitude = std::sqrt(a * a + b * b);
    const auto signal_rms = amplitude / std::sqrt(2.);
    return {amplitude, 20 * std::log10(std::max(1e-12, std::sqrt(residual / count) / std::max(signal_rms, 1e-12)))};
}
double difference(std::span<const float> a, std::span<const float> b) {
    double worst = 0;
    for (std::size_t i = 0; i < a.size(); ++i) worst = std::max(worst, std::abs(static_cast<double>(a[i]) - b[i]));
    return worst;
}
} // namespace

TEST_CASE("Modulation flanger at zero depth matches the calculated comb response", "[audio][modulation]") {
    // At 48 kHz, 5 ms is exactly 240 frames. The wet path is z^-D / (1 - feedback z^-D).
    constexpr double delay_frames = 240;
    for (const double feedback : {0., .5, -.5, .8}) {
        const auto state = configured({{"mode", std::int32_t{1}}, {"depth", 0.}, {"delay", 5.}, {"feedback", feedback * 100.},
                                       {"mix", 100.}, {"low-cut", 20.}, {"stereo-phase", 0.}});
        for (const double frequency : {500., 1'000., 1'500., 2'000., 3'000.}) {
            const auto input = sine(rate, frequency, .05, 1.);
            const auto result = run(state, input);
            const auto measured = measure(std::span<const float>(result.left).last(24'000), frequency);
            const auto omega = 2 * pi * frequency / rate;
            const std::complex<double> delayed = std::polar(1., -omega * delay_frames);
            const auto expected = std::abs(delayed / (1. - feedback * delayed));
            INFO("fb " << feedback << " hz " << frequency);
            CHECK_THAT(20 * std::log10(measured.amplitude / .05), WithinAbs(20 * std::log10(expected), .05));
        }
    }
    // Also for a non-integer delay with no modulation, where the cubic interpolation is in use.
    const auto state = configured({{"mode", std::int32_t{1}}, {"depth", 0.}, {"delay", 5.005}, {"feedback", 30.},
                                   {"mix", 100.}, {"low-cut", 20.}, {"stereo-phase", 0.}});
    const auto input = sine(rate, 1'000, .05, 1.);
    const auto result = run(state, input);
    const auto measured = measure(std::span<const float>(result.left).last(24'000), 1'000);
    const auto D = 5.005 * rate / 1000.;
    const auto omega = 2 * pi * 1'000 / rate;
    const std::complex<double> delayed = std::polar(1., -omega * D);
    const auto expected = std::abs(delayed / (1. - .3 * delayed));
    CHECK_THAT(20 * std::log10(measured.amplitude / .05), WithinAbs(20 * std::log10(expected), .08));
}

TEST_CASE("Modulation LFO follows the song position for renders and seeks", "[audio][modulation]") {
    const auto input = noise(12'000, 5, .3f);
    Signal second = input;
    for (std::size_t i = 0; i < second.size(); ++i) second[i] = static_cast<float>(.2 * std::sin(2 * pi * 311 * static_cast<double>(i) / rate));
    for (const auto shape : {std::int32_t{0}, std::int32_t{1}}) {
        const auto state = configured({{"mode", std::int32_t{1}}, {"sync", std::int32_t{9}}, {"depth", 4.}, {"delay", 5.},
                                       {"feedback", 20.}, {"mix", 100.}, {"lfo-shape", shape}, {"stereo-phase", 60.}});
        const Clock clock({{{1}, {0}, 120'000}});
        const auto from_zero = run(state, input, second, 256, &clock, 0);
        // At 120 BPM a quarter note is 24,000 frames, one whole LFO cycle. Starting there must sound the same.
        const auto from_cycle = run(state, input, second, 137, &clock, 24'000);
        CHECK(from_zero.left == from_cycle.left);
        CHECK(from_zero.right == from_cycle.right);
        // A seek to another cycle also lands on the same phase.
        const auto other_cycle = run(state, input, second, 193, &clock, 48'000);
        CHECK(from_zero.left == other_cycle.left);
        CHECK(from_zero.right == other_cycle.right);
    }
}

TEST_CASE("Modulation chorus voices and stereo phase shape the movement", "[audio][modulation]") {
    const auto input = sine(rate, 440, .2, .8);
    const auto one = configured({{"mode", std::int32_t{0}}, {"voices", std::int32_t{1}}, {"depth", 3.}, {"delay", 8.},
                                 {"mix", 100.}, {"stereo-phase", 0.}, {"rate", 1.}});
    const auto four_same = configured({{"mode", std::int32_t{0}}, {"voices", std::int32_t{4}}, {"depth", 3.}, {"delay", 8.},
                                       {"mix", 100.}, {"stereo-phase", 0.}, {"rate", 1.}});
    const auto four_wide = configured({{"mode", std::int32_t{0}}, {"voices", std::int32_t{4}}, {"depth", 3.}, {"delay", 8.},
                                       {"mix", 100.}, {"stereo-phase", 90.}, {"rate", 1.}});
    const auto a = run(one, input, input);
    const auto b = run(four_same, input, input);
    const auto c = run(four_wide, input, input);
    CHECK(difference(a.left, a.right) == 0);
    CHECK(difference(b.left, b.right) == 0);
    CHECK(difference(a.left, b.left) > 1e-3);
    CHECK(difference(c.left, c.right) > 1e-3);
    CHECK(peak(c.left) < 2.);
    // Triangle shape gives a different movement from sine but stays bounded.
    const auto triangle = configured({{"mode", std::int32_t{0}}, {"voices", std::int32_t{4}}, {"depth", 3.}, {"delay", 8.},
                                     {"mix", 100.}, {"stereo-phase", 90.}, {"rate", 1.}, {"lfo-shape", std::int32_t{1}}});
    const auto t = run(triangle, input, input);
    CHECK(difference(c.left, t.left) > 1e-2);
    CHECK(peak(t.left) < 2.);
}

TEST_CASE("Modulation feedback stays bounded at its maximum for every mode and shape", "[audio][modulation]") {
    const auto input = noise(72'000, 11, .7f);
    for (int round = 0; round < 12; ++round) {
        auto state = devices().effect_defaults("kj.modulation");
        const auto set = [&](std::string_view id, double value) {
            std::ranges::find(state.parameters, id, &DeviceParameter::id)->value = value;
        };
        const auto set_int = [&](std::string_view id, std::int32_t value) {
            std::ranges::find(state.parameters, id, &DeviceParameter::id)->value = value;
        };
        set_int("mode", round % 2 ? 1 : 0);
        set("rate", .05 + round * .7);
        set("depth", round % 3 == 0 ? 20. : 4.);
        set("delay", 0.1 + round * 2.8);
        set("feedback", round % 2 ? 95. : -95.);
        set("mix", 100.);
        set_int("voices", 1 + round % 8);
        set("stereo-phase", round % 2 ? 180. : -180.);
        set("low-cut", 20. + round * 100.);
        set_int("lfo-shape", round % 2 ? 1 : 0);
        const auto result = run(devices().effective_effect(state), input);
        INFO("round " << round);
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));
        CHECK(std::ranges::all_of(result.right, [](float x) { return std::isfinite(x); }));
        CHECK(peak(result.left) < 100.);
        CHECK(peak(result.right) < 100.);
    }
}

TEST_CASE("Modulation voices keep the wet level about the same", "[audio][modulation]") {
    const auto input = noise(rate * 2, 23, .3f);
    const auto rms = [](std::span<const float> samples) {
        double total = 0;
        for (const auto value : samples) total += static_cast<double>(value) * value;
        return std::sqrt(total / static_cast<double>(samples.size()));
    };
    double reference = 0;
    for (const auto voices : {1, 3, 8}) {
        const auto state = configured({{"mode", std::int32_t{0}}, {"voices", std::int32_t{voices}}, {"mix", 100.},
                                       {"feedback", 0.}, {"depth", 2.}, {"delay", 8.}, {"rate", 1.}, {"stereo-phase", 90.}});
        const auto result = run(state, input, input);
        const auto level = rms(std::span<const float>(result.left).last(rate));
        if (voices == 1) reference = level;
        INFO("voices " << voices << " dB " << 20 * std::log10(level / reference));
        CHECK_THAT(20 * std::log10(level / reference), WithinAbs(0., 1.5));
    }
}

TEST_CASE("Modulation discrete changes finish their fade before the next one", "[audio][modulation]") {
    const auto tone = sine(rate, 200, .5, 2.2);
    const auto check = [&](const DeviceState& state, const std::function<void(RetainedProcessor&, std::size_t)>& change) {
        const auto result = run(state, tone, tone, 256, nullptr, 0, change);
        double worst = 0;
        for (std::size_t i = 1; i < result.left.size(); ++i)
            worst = std::max(worst, std::abs(static_cast<double>(result.left[i]) - result.left[i - 1]));
        INFO("worst step " << worst);
        CHECK(worst < .08);
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));
    };
    const auto base = configured({{"mode", std::int32_t{0}}, {"voices", std::int32_t{1}}, {"depth", 3.}, {"delay", 8.},
                                  {"feedback", 0.}, {"mix", 100.}, {"stereo-phase", 0.}, {"rate", .8}});
    check(base, [](RetainedProcessor& effect, std::size_t at) {
        if (at && at % 3'072 == 0) effect.deliver("voices", static_cast<std::int32_t>(at / 3'072 % 8 + 1));
    });
    check(base, [](RetainedProcessor& effect, std::size_t at) {
        if (at && at % 4'096 == 0) effect.deliver("mode", static_cast<std::int32_t>(at / 4'096 % 2));
    });
    check(base, [](RetainedProcessor& effect, std::size_t at) {
        if (at && at % 4'096 == 0) effect.deliver("lfo-shape", static_cast<std::int32_t>(at / 4'096 % 2));
    });
    check(base, [](RetainedProcessor& effect, std::size_t at) {
        static constexpr std::int32_t choices[]{0, 6, 9, 3};
        if (at && at % 6'144 == 0) effect.deliver("sync", choices[(at / 6'144) % 4]);
    });
}

TEST_CASE("Modulation parameters move without clicks, independent of block size and without allocations", "[audio][modulation]") {
    const auto input_l = noise(24'000, 19, .25f);
    Signal input_r(input_l.size());
    for (std::size_t i = 0; i < input_r.size(); ++i)
        input_r[i] = static_cast<float>(std::sin(2 * pi * 277 * static_cast<double>(i) / rate) * .2);
    const auto state = configured({{"mode", std::int32_t{0}}, {"rate", .8}, {"depth", 3.}, {"delay", 7.}, {"feedback", -35.},
                                   {"mix", 80.}, {"voices", std::int32_t{4}}, {"stereo-phase", 120.}, {"low-cut", 150.},
                                   {"lfo-shape", std::int32_t{1}}});
    const auto reference = run(state, input_l, input_r, 256);
    for (const std::size_t block : {1u, 7u, 64u, 193u}) {
        const auto other = run(state, input_l, input_r, block);
        INFO("block " << block);
        CHECK(other.left == reference.left);
        CHECK(other.right == reference.right);
    }
    const auto tone = sine(rate, 220, .2, 2.5);
    const auto result = run(state, tone, tone, 64, nullptr, 0, [](RetainedProcessor& effect, std::size_t at) {
        if (at == 10'000) effect.deliver("depth", 7.);
        if (at == 28'000) effect.deliver("delay", 13.);
        if (at == 46'000) effect.deliver("feedback", 60.);
        if (at == 64'000) effect.deliver("stereo-phase", -90.);
        if (at == 82'000) effect.deliver("mix", 35.);
        if (at == 100'000) effect.deliver("mode", std::int32_t{1});
        if (at == 112'000) effect.deliver("sync", std::int32_t{6});
    });
    double worst_step = 0;
    for (std::size_t i = 1; i < result.left.size(); ++i)
        worst_step = std::max(worst_step, std::abs(static_cast<double>(result.left[i]) - result.left[i - 1]));
    INFO("worst step " << worst_step);
    CHECK(worst_step < .10);
    CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));

    auto effect = provider().create_processor(state, {rate, 256, 2, true});
    effect->activate();
    effect->reset();
    auto left = input_l, right = input_r;
    begin_allocation_count();
    for (std::size_t at = 0; at + 256 <= left.size(); at += 256) {
        effect->deliver("depth", 1. + static_cast<double>(at % 4'000) / 500.);
        effect->deliver("feedback", static_cast<double>(at % 10'000) / 100. - 50.);
        effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(left).subspan(at, 256), std::span(right).subspan(at, 256));
    }
    CHECK(end_allocation_count() == 0);
}

TEST_CASE("Moving delay interpolation keeps treble and rejects distortion", "[audio][modulation]") {
    constexpr double frequency = 10'000;
    const auto evaluate = [&](bool cubic_interp, bool moving) {
        kj::native::dsp::ModulatedDelay line;
        line.prepare(1024);
        Signal out(rate), in = sine(rate, frequency, .5, 1.);
        for (std::size_t i = 0; i < in.size(); ++i) {
            line.push(in[i]);
            const auto age = 100.5 + (moving ? 2. * std::sin(2 * pi * 3. * static_cast<double>(i) / rate) : 0.);
            out[i] = cubic_interp ? line.tap_cubic(age) : line.tap_linear(age);
        }
        // Compare with the ideal band-limited sine at the same moving position.
        double error = 0, signal = 0;
        for (std::size_t i = 12'000; i < in.size(); ++i) {
            const auto age = 100.5 + (moving ? 2. * std::sin(2 * pi * 3. * static_cast<double>(i) / rate) : 0.);
            const auto ideal = .5 * std::sin(2 * pi * frequency * (static_cast<double>(i) - age) / rate);
            error += (out[i] - ideal) * (out[i] - ideal);
            signal += ideal * ideal;
        }
        const auto measured = measure(std::span<const float>(out).last(12'000), frequency);
        return std::pair{20 * std::log10(measured.amplitude / .5),
                         10 * std::log10(error / std::max(signal, 1e-12))};
    };
    const auto [linear_loss, linear_error] = evaluate(false, false);
    const auto [cubic_loss, cubic_error] = evaluate(true, false);
    const auto [moving_linear_loss, moving_linear_error] = evaluate(false, true);
    const auto [moving_cubic_loss, moving_cubic_error] = evaluate(true, true);
    INFO("fixed: linear loss " << linear_loss << " dB error " << linear_error << " dB, cubic loss " << cubic_loss
                               << " dB error " << cubic_error << " dB; moving: linear loss " << moving_linear_loss
                               << " dB error " << moving_linear_error << " dB, cubic loss " << moving_cubic_loss
                               << " dB error " << moving_cubic_error << " dB");
    CHECK(cubic_loss > -1.);
    CHECK(cubic_loss > linear_loss + 1.);
    CHECK(cubic_error < linear_error - 5.);
    CHECK(moving_cubic_error < moving_linear_error - 2.);
}

TEST_CASE("Modulation parameters are discoverable, saved, automated and undone", "[contract][modulation]") {
    const auto& catalog = devices();
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    const auto text = discovery.str();
    CHECK(text.find("\"id\":\"kj.modulation\",\"name\":\"Modulation\",\"kind\":\"processor\"") != std::string::npos);
    for (const auto* id : {"mode", "rate", "sync", "depth", "delay", "feedback", "mix", "voices", "stereo-phase", "low-cut", "lfo-shape"})
        CHECK(text.find("\"id\":\"" + std::string(id) + '"') != std::string::npos);
    CHECK(text.find("\"id\":\"feedback\",\"label\":\"Feedback\",\"type\":\"continuous\",\"unit\":\"%\",\"minimum\":-95,\"maximum\":95") != std::string::npos);
    CHECK(text.find("\"activeWhen\":[{\"parameter\":\"mode\",\"values\":[0]}]") != std::string::npos);

    Session session(Project{"Modulation", 120'000, 1, {}}, catalog);
    const auto setup = session.commit(0, std::array<Command, 1>{AddTrack{"Track"}}).state;
    const auto track = setup.project->tracks.front().id.value;
    const Command add[]{AddInsert{track, "kj.modulation", 0}};
    const auto inserted = session.commit(setup.revision, add).state;
    const auto slot = inserted.project->tracks.front().inserts.front().id;
    std::istringstream batch("KJ-EDIT 1\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"mode\" \"i:1\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"rate\" \"1.2hz\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"depth\" \"5ms\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"delay\" \"9ms\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"feedback\" \"-42%\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"mix\" \"65%\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"voices\" \"i:5\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"stereo-phase\" \"120deg\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"low-cut\" \"180hz\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"lfo-shape\" \"i:1\"\n"
        "automation.set 1 " + std::to_string(slot.value) + " \"depth\" 0:1000,960:8000\n"
        "automation.set 1 " + std::to_string(slot.value) + " \"feedback\" 0:-20000,960:40000\n");
    const auto commands = read_batch(batch);
    const auto before = session.snapshot();
    const auto candidate = session.preview(before.revision, commands);
    const auto committed = session.commit(before.revision, commands);
    CHECK(*candidate.state.project == *committed.state.project);
    const auto& state = committed.state.project->tracks.front().inserts.front().state;
    CHECK(*device_value(state, "mode") == ParameterValue{std::int32_t{1}});
    CHECK(*device_value(state, "depth") == ParameterValue{5.});
    CHECK(*device_value(state, "feedback") == ParameterValue{-42.});
    CHECK(*device_value(state, "voices") == ParameterValue{std::int32_t{5}});
    CHECK(*device_value(state, "lfo-shape") == ParameterValue{std::int32_t{1}});
    CHECK(committed.state.project->tracks.front().automation.size() == 2);
    CHECK_THROWS_AS(session.commit(committed.state.revision, std::array<Command, 1>{
        SetInsertParameter{track, slot, "feedback", 96.0}}), Error);
    CHECK_THROWS_AS(session.commit(committed.state.revision, std::array<Command, 1>{
        SetInsertParameter{track, slot, "voices", 9.0}}), Error);
    const auto undone = session.undo(committed.state.revision);
    CHECK(*undone.project == *before.project);
    const auto redone = session.redo(undone.revision);
    CHECK(*redone.project == *committed.state.project);
    std::stringstream saved;
    write_project(saved, *redone.project);
    CHECK(read_project(saved) == *redone.project);
}
