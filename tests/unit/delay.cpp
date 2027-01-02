// MIX-014 (#333): the extended native delay, its compatibility with earlier projects and its real-time guarantees.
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
#include <chrono>
#include <cmath>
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
const InstrumentProvider& provider() { return *devices().processor_effect("kj.delay"); }

DeviceState configured(std::initializer_list<std::pair<std::string_view, ParameterValue>> changes) {
    auto state = devices().effect_defaults("kj.delay");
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
Run run(const DeviceState& state, Signal input, Signal second = {}, std::size_t block = 256,
        const Clock* clock = nullptr, unsigned sample_rate = rate,
        const std::function<void(RetainedProcessor&, std::size_t)>& before = {}) {
    Run result{provider().create_processor(state, {sample_rate, 256, 2, true}), std::move(input),
               second.empty() ? Signal(input.size()) : std::move(second)};
    if (result.right.size() != result.left.size()) result.right.resize(result.left.size());
    (void)result.effect->activate();
    result.effect->reset();
    std::vector<ProcessorParameter> points;
    for (std::size_t at = 0; at < result.left.size(); at += block) {
        const auto count = std::min(block, result.left.size() - at);
        if (before) before(*result.effect, at);
        ProcessorContext context{at, {}, 120'000, 4, 4, false};
        if (clock) {
            context.tick = clock->tick(at);
            context.milli_bpm = clock->index.tempo_at(context.tick);
            context.clock = clock;
        }
        result.effect->process(context, {}, std::span(result.left).subspan(at, count), std::span(result.right).subspan(at, count));
    }
    return result;
}

double peak(std::span<const float> samples) {
    double largest = 0;
    for (const auto value : samples) largest = std::max(largest, std::abs(static_cast<double>(value)));
    return largest;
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
// The delay as it was written before #333, kept here as the independent sample-identical reference.
struct LegacyDelay {
    double mix{}, feedback{}, time_ms{};
    int sync{};
    std::array<std::vector<float>, 2> buffer;
    size_t cursor{};
    void allocate(unsigned sample_rate) {
        for (auto& line : buffer) line.assign(2 * static_cast<std::size_t>(sample_rate) + 2, 0.f);
    }
    void synced(double sample_rate, const ProcessorContext& context, std::span<float> left, std::span<float> right) {
        static constexpr std::int64_t ticks_table[]{0, 120, 160, 240, 320, 360, 480, 640, 720, 960, 1280, 1440, 1920};
        const auto capacity = static_cast<double>(buffer[0].size() - 2);
        const auto wet = static_cast<float>(mix / 100), fb = static_cast<float>(feedback / 100);
        for (std::size_t done = 0; done < left.size();) {
            const auto frame = context.frame + done;
            const auto lag_of = [&](unsigned tempo, std::int64_t ticks) {
                return sample_rate * 60'000 * static_cast<double>(ticks) / (960. * tempo);
            };
            auto ticks = ticks_table[static_cast<std::size_t>(sync)];
            while (lag_of(context.milli_bpm, ticks) > capacity) ticks /= 2;
            auto count = left.size() - done;
            auto lag = std::round(lag_of(context.milli_bpm, ticks)), drift = 0.;
            if (context.clock) {
                const auto line = context.clock->tick(frame).value / ticks * ticks;
                const auto begin = context.clock->frame({line}), end = context.clock->frame({line + ticks});
                const auto previous = line ? static_cast<double>(begin - context.clock->frame({line - ticks}))
                                           : static_cast<double>(end - begin);
                const auto current = static_cast<double>(end - begin);
                if (end > frame) count = std::min(count, static_cast<std::size_t>(end - frame));
                if (std::abs(current - previous) > 1.5 && std::max(current, previous) <= capacity) {
                    drift = (current - previous) / current;
                    lag = previous + static_cast<double>(frame - begin) * drift;
                } else if (std::abs(current - lag) > 1.5) {
                    lag = std::min(current, capacity);
                }
            }
            for (std::size_t i = done; i < done + count; ++i, lag += drift) {
                const auto whole = static_cast<std::size_t>(lag);
                const auto part = static_cast<float>(lag - static_cast<double>(whole));
                unsigned c = 0;
                for (auto channel : {std::span<float>(left), std::span<float>(right)}) {
                    auto& line = buffer[c++];
                    auto& x = channel[i];
                    const auto size = line.size();
                    const auto y = std::lerp(line[(cursor + size - whole) % size], line[(cursor + size - whole - 1) % size], part);
                    line[cursor] = x + fb * y;
                    x += wet * (y - x);
                }
                cursor = (cursor + 1) % buffer[0].size();
            }
            done += count;
        }
    }
    void free(double sample_rate, std::span<float> left, std::span<float> right) {
        const auto size = buffer[0].size();
        const auto delay = static_cast<size_t>(std::round(sample_rate * time_ms / 1000));
        const auto wet = static_cast<float>(mix / 100), fb = static_cast<float>(feedback / 100);
        for (std::size_t i = 0; i < left.size(); ++i) {
            unsigned c = 0;
            for (auto channel : {std::span<float>(left), std::span<float>(right)}) {
                auto& line = buffer[c];
                auto& x = channel[i];
                const auto y = line[(cursor + size - delay) % size];
                line[cursor] = x + fb * y;
                x += wet * (y - x);
                ++c;
            }
            cursor = (cursor + 1) % size;
        }
    }
    void run(unsigned sample_rate, Signal& left, Signal& right, std::size_t block, const Clock* clock) {
        allocate(sample_rate);
        for (std::size_t at = 0; at < left.size(); at += block) {
            const auto count = std::min(block, left.size() - at);
            ProcessorContext context{at, {}, 120'000, 4, 4, false};
            if (clock) {
                context.tick = clock->tick(at);
                context.milli_bpm = clock->index.tempo_at(context.tick);
                context.clock = clock;
            }
            auto l = std::span(left).subspan(at, count), r = std::span(right).subspan(at, count);
            if (sync) synced(sample_rate, context, l, r);
            else free(sample_rate, l, r);
        }
    }
};
} // namespace

TEST_CASE("Delay opens earlier schemas without changing their values", "[persistence][delay]") {
    const auto second = devices().effective_effect({"kj.delay", 2,
        {{"feedback", 42.}, {"mix", 37.}, {"sync", std::int32_t{6}}, {"time", 321.}}});
    CHECK(second.schema == 3);
    CHECK(second.parameters.size() == 16);
    const auto value = [&](std::string_view id) { return *device_value(second, id); };
    CHECK((value("feedback") == ParameterValue{42.} && value("mix") == ParameterValue{37.} &&
           value("sync") == ParameterValue{std::int32_t{6}} && value("time") == ParameterValue{321.}));
    CHECK((value("link") == ParameterValue{true} && value("time-right") == ParameterValue{321.} &&
           value("sync-right") == ParameterValue{std::int32_t{0}} && value("ping-pong") == ParameterValue{false} &&
           value("width") == ParameterValue{100.} && value("low-cut") == ParameterValue{20.} &&
           value("high-cut") == ParameterValue{20000.} && value("mod-rate") == ParameterValue{.5} &&
           value("mod-depth") == ParameterValue{0.} && value("saturation") == ParameterValue{0.} &&
           value("ducking") == ParameterValue{0.} && value("time-mode") == ParameterValue{std::int32_t{0}}));
    const auto first = devices().effective_effect({"kj.delay", 1,
        {{"feedback", .5}, {"mix", .5}, {"sync", std::int32_t{0}}, {"time", .4}}});
    CHECK(first.schema == 3);
    CHECK(*device_value(first, "mix") == ParameterValue{50.});
    CHECK(*device_value(first, "feedback") == ParameterValue{30.});
    CHECK(*device_value(first, "time") == ParameterValue{201.});
    CHECK(devices().effective_automation({"kj.delay", 1, {}}, "time", 500'000) == 251'000);
    CHECK(devices().effective_automation({"kj.delay", 2, {}}, "time", 321'000) == 321'000);
}

TEST_CASE("Delay with its new controls at neutral matches the earlier effect sample for sample", "[audio][delay]") {
    const auto input_l = noise(40'000, 7, .32f);
    Signal input_r(input_l.size());
    for (std::size_t i = 0; i < input_r.size(); ++i)
        input_r[i] = static_cast<float>(.25 * std::sin(2 * pi * 173. * static_cast<double>(i) / rate)) + .5f * input_l[i];
    // Free time over the old range with a non-default mix and feedback.
    for (const auto time_ms : {251., 371., 501.}) {
        const DeviceState old{"kj.delay", 2, {{"feedback", 55.}, {"mix", 37.}, {"sync", std::int32_t{0}}, {"time", time_ms}}};
        const auto migrated = devices().effective_effect(old);
        auto left = input_l, right = input_r;
        LegacyDelay reference;
        reference.mix = 37;
        reference.feedback = 55;
        reference.time_ms = time_ms;
        reference.run(rate, left, right, 193, nullptr);
        for (const std::size_t block : {1u, 7u, 64u, 256u, 1024u}) {
            const auto result = run(migrated, input_l, input_r, block);
            INFO("time " << time_ms << " block " << block);
            CHECK(result.left == left);
            CHECK(result.right == right);
        }
    }
    // Synced, including a tempo change and a note value that must halve to fit the two-second line.
    const Clock clock({{{1}, {0}, 120'000}, {{2}, {960}, 80'000}});
    for (const auto choice : {6, 12}) {
        const DeviceState old{"kj.delay", 2, {{"feedback", 50.}, {"mix", 100.}, {"sync", std::int32_t{choice}}, {"time", 251.}}};
        const auto migrated = devices().effective_effect(old);
        auto left = input_l, right = input_r;
        LegacyDelay reference;
        reference.mix = 100;
        reference.feedback = 50;
        reference.sync = choice;
        reference.time_ms = 251;
        reference.run(rate, left, right, 512, &clock);
        const auto result = run(migrated, input_l, input_r, 512, &clock);
        INFO("sync " << choice);
        CHECK(result.left == left);
        CHECK(result.right == right);
    }
    // The neutral schema 3 state itself, as a new project saves it, is also the old effect.
    const auto defaults = devices().effect_defaults("kj.delay");
    Signal left = input_l, right = input_r;
    LegacyDelay reference;
    reference.mix = 25;
    reference.feedback = 24;
    reference.time_ms = 251;
    reference.run(rate, left, right, 256, nullptr);
    const auto result = run(defaults, input_l, input_r, 256);
    CHECK(result.left == left);
    CHECK(result.right == right);
}

TEST_CASE("Delay repeats land on their frame for free and synced times, also when unlinked", "[audio][delay]") {
    auto input = Signal(60'000);
    input[0] = 1;
    // Free left 100 ms and unlinked right 150 ms at 48 kHz.
    const auto free_state = configured({{"mix", 100.}, {"feedback", 0.}, {"link", false}, {"time", 100.}, {"time-right", 150.}});
    const auto free_run = run(free_state, input, input);
    CHECK(free_run.left[4'800] == 1.f);
    CHECK(free_run.right[7'200] == 1.f);
    CHECK(free_run.left[7'200] == 0.f);
    // Synced left 1/8 at 120 BPM = 12,000 frames; right 1/4 = 24,000 frames.
    const auto synced_state = configured({{"mix", 100.}, {"feedback", 0.}, {"link", false}, {"sync", std::int32_t{6}},
                                         {"sync-right", std::int32_t{9}}});
    const Clock synced_clock({{{1}, {0}, 120'000}});
    const auto synced_run = run(synced_state, input, input, 256, &synced_clock);
    CHECK(synced_run.left[12'000] == 1.f);
    CHECK(synced_run.right[24'000] == 1.f);
    CHECK(synced_run.left[24'000] == 0.f);
    // Through a tempo change from 120 to 80 BPM at the first beat the left repeats land on the eighths.
    const auto changed_state = configured({{"mix", 100.}, {"feedback", 50.}, {"sync", std::int32_t{6}}});
    const Clock changed_clock({{{1}, {0}, 120'000}, {{2}, {960}, 80'000}});
    const auto changed = run(changed_state, input, input, 512, &changed_clock);
    for (std::int64_t beat = 1; beat <= 3; ++beat) {
        const auto expected = changed_clock.frame({beat * 480});
        const auto window = std::span<const float>(changed.left).subspan(static_cast<std::size_t>(expected) - 3, 7);
        const auto at = static_cast<std::size_t>(std::ranges::max_element(window) - window.begin()) + static_cast<std::size_t>(expected) - 3;
        INFO("beat " << beat << " expected " << expected << " found " << at);
        CHECK(std::abs(static_cast<long long>(at) - static_cast<long long>(expected)) <= 2);
        CHECK(changed.left[at] > 0.f);
    }
}

TEST_CASE("Delay stereo width and ping-pong shape the repeats", "[audio][delay]") {
    auto left_in = Signal(50'000), right_in = Signal(50'000);
    left_in[0] = 1;
    // Ping-pong: left at 100 ms, right at 200 ms, left at 300 ms, with 50 % feedback.
    const auto ping = configured({{"mix", 100.}, {"feedback", 50.}, {"time", 100.}, {"ping-pong", true}});
    const auto p = run(ping, left_in, left_in);
    CHECK_THAT(p.left[4'800], WithinAbs(1, 1e-6));
    CHECK_THAT(p.right[4'800], WithinAbs(0, 1e-6));
    CHECK_THAT(p.right[9'600], WithinAbs(.5, 1e-6));
    CHECK_THAT(p.left[9'600], WithinAbs(0, 1e-6));
    CHECK_THAT(p.left[14'400], WithinAbs(.25, 1e-6));
    // Width 0 collapses the wet repeats to mono; width 200 widens the side signal.
    const auto mono = configured({{"mix", 100.}, {"feedback", 0.}, {"width", 0.}});
    const auto m = run(mono, left_in, right_in);
    CHECK_THAT(m.left[12'048], WithinAbs(.5, 1e-6));
    CHECK_THAT(m.right[12'048], WithinAbs(.5, 1e-6));
    const auto wide = configured({{"mix", 100.}, {"feedback", 0.}, {"width", 200.}});
    const auto w = run(wide, left_in, right_in);
    CHECK_THAT(w.left[12'048], WithinAbs(1.5, 1e-5));
    CHECK_THAT(w.right[12'048], WithinAbs(-.5, 1e-5));
}

TEST_CASE("Delay tone filters and saturation act inside the feedback path", "[audio][delay]") {
    // A 100 Hz burst through a 1 kHz low cut loses its low tail while the first repeat stays whole.
    const auto rms = [](std::span<const float> samples) {
        double total = 0;
        for (const auto sample : samples) total += static_cast<double>(sample) * sample;
        return std::sqrt(total / static_cast<double>(samples.size()));
    };
    auto burst = sine(rate, 100, .4, .2);
    burst.resize(rate);
    const auto neutral = run(configured({{"mix", 100.}, {"feedback", 60.}, {"time", 50.}}), burst);
    const auto thin = run(configured({{"mix", 100.}, {"feedback", 60.}, {"time", 50.}, {"low-cut", 1'000.}}), burst);
    const auto tail_from = static_cast<std::size_t>(rate * .35);
    const auto later = std::span<const float>(neutral.left).subspan(tail_from);
    const auto thin_later = std::span<const float>(thin.left).subspan(tail_from);
    CHECK(peak(std::span<const float>(thin.left).subspan(0, rate / 5)) > .35);
    CHECK(rms(thin_later) < rms(later) * .1);
    // An 8 kHz burst through a 2 kHz high cut likewise darkens.
    auto high = sine(rate, 8'000, .4, .1);
    high.resize(rate);
    const auto bright = run(configured({{"mix", 100.}, {"feedback", 60.}, {"time", 20.}}), high);
    const auto dark = run(configured({{"mix", 100.}, {"feedback", 60.}, {"time", 20.}, {"high-cut", 2'000.}}), high);
    CHECK(rms(std::span<const float>(dark.left).subspan(tail_from)) <
          rms(std::span<const float>(bright.left).subspan(tail_from)) * .1);
    // Saturation leaves the first repeat alone and compresses the feedback signal.
    auto impulse = Signal(10'000);
    impulse[0] = .9f;
    const auto clean = run(configured({{"mix", 100.}, {"feedback", 80.}, {"time", 10.}}), impulse);
    const auto driven = run(configured({{"mix", 100.}, {"feedback", 80.}, {"time", 10.}, {"saturation", 100.}}), impulse);
    CHECK_THAT(clean.left[480], WithinAbs(.9, 1e-6));
    CHECK_THAT(driven.left[480], WithinAbs(.9, 1e-6));
    CHECK(std::abs(driven.left[960]) < std::abs(clean.left[960]));
    CHECK(std::abs(driven.left[960]) > 0.f);
}

TEST_CASE("Delay feedback stays bounded at its maximum and every tone setting", "[audio][delay]") {
    std::minstd_rand random(33);
    const auto input = noise(96'000, 9, .8f);
    for (int round = 0; round < 8; ++round) {
        auto state = devices().effect_defaults("kj.delay");
        const auto set = [&](std::string_view id, double value) {
            std::ranges::find(state.parameters, id, &DeviceParameter::id)->value = value;
        };
        const auto switch_on = [&](std::string_view id, bool value) {
            std::ranges::find(state.parameters, id, &DeviceParameter::id)->value = value;
        };
        set("mix", 100.);
        set("feedback", 95.);
        set("time", 5. + static_cast<double>(round) * 12.);
        set("low-cut", round % 2 ? 600. : 20.);
        set("high-cut", round % 3 ? 2'000. : 20'000.);
        set("saturation", round % 2 ? 100. : 0.);
        switch_on("ping-pong", round % 2 == 1);
        set("width", round == 3 ? 200. : 100.);
        set("mod-depth", round % 2 ? 8. : 0.);
        set("mod-rate", 1. + round * .3);
        set("ducking", round % 2 ? 100. : 0.);
        const auto result = run(devices().effective_effect(state), input);
        INFO("round " << round);
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));
        CHECK(std::ranges::all_of(result.right, [](float x) { return std::isfinite(x); }));
        CHECK(peak(result.left) < 100.);
        CHECK(peak(result.right) < 100.);
    }
}

TEST_CASE("Delay output does not depend on block size and does not allocate in the callback", "[audio][delay]") {
    const auto input_l = noise(32'000, 17, .25f);
    Signal input_r(input_l.size());
    for (std::size_t i = 0; i < input_r.size(); ++i)
        input_r[i] = static_cast<float>(std::sin(2 * pi * 311 * static_cast<double>(i) / rate) * .2);
    const auto state = configured({{"mix", 70.}, {"feedback", 70.}, {"time", 80.}, {"time-right", 110.}, {"link", false},
                                   {"sync", std::int32_t{0}}, {"sync-right", std::int32_t{0}}, {"low-cut", 120.},
                                   {"high-cut", 6'000.}, {"mod-rate", .7}, {"mod-depth", 2.}, {"saturation", 35.},
                                   {"ducking", 45.}, {"width", 130.}});
    const auto reference = run(state, input_l, input_r, 256);
    for (const std::size_t block : {1u, 7u, 64u, 193u}) {
        const auto other = run(state, input_l, input_r, block);
        INFO("block " << block);
        CHECK(other.left == reference.left);
        CHECK(other.right == reference.right);
    }
    auto effect = provider().create_processor(state, {rate, 256, 2, true});
    effect->activate();
    effect->reset();
    Signal left = input_l, right = input_r;
    begin_allocation_count();
    for (std::size_t at = 0; at + 256 <= left.size(); at += 256) {
        effect->deliver("feedback", 40. + static_cast<double>(at % 3'000) / 100.);
        effect->deliver("time", 80. + static_cast<double>(at) / 640.);
        effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(left).subspan(at, 256), std::span(right).subspan(at, 256));
    }
    CHECK(end_allocation_count() == 0);
}

TEST_CASE("Delay changes Time, Sync and time mode while playing without a click", "[audio][delay]") {
    const auto input = sine(rate, 220, .2, 2.2);
    const auto check = [&](const DeviceState& state, const std::function<void(RetainedProcessor&, std::size_t)>& change) {
        const auto result = run(state, input, input, 64, nullptr, rate, change);
        double worst_step = 0;
        for (std::size_t i = 1; i < result.left.size(); ++i)
            worst_step = std::max(worst_step, std::abs(static_cast<double>(result.left[i]) - result.left[i - 1]));
        INFO("worst step " << worst_step);
        CHECK(worst_step < .09);
        CHECK(std::ranges::all_of(result.left, [](float x) { return std::isfinite(x); }));
    };
    const auto base = configured({{"mix", 100.}, {"feedback", 45.}, {"time", 120.}});
    check(base, [](RetainedProcessor& effect, std::size_t at) {
        if (at == 20'000 || at == 50'000) effect.deliver("time", at == 20'000 ? 420. : 60.);
    });
    check(base, [](RetainedProcessor& effect, std::size_t at) {
        if (at == 20'000) effect.deliver("sync", std::int32_t{6});
        if (at == 50'000) effect.deliver("sync", std::int32_t{0});
    });
    const auto glide = configured({{"mix", 100.}, {"feedback", 45.}, {"time", 120.}, {"time-mode", std::int32_t{1}}});
    check(glide, [](RetainedProcessor& effect, std::size_t at) {
        if (at == 20'000) effect.deliver("time", 420.);
    });
    // A change of time mode itself while a time move is in progress also stays continuous.
    check(base, [](RetainedProcessor& effect, std::size_t at) {
        if (at == 15'000) effect.deliver("time", 320.);
        if (at == 20'000) effect.deliver("time-mode", std::int32_t{1});
    });
}

TEST_CASE("Delay fractional free times match the old effect with automated Mix or Feedback at 44.1 kHz", "[audio][delay]") {
    constexpr unsigned sample_rate = 44'100;
    const auto input_l = noise(sample_rate, 31, .3f);
    Signal input_r(input_l.size());
    for (std::size_t i = 0; i < input_r.size(); ++i)
        input_r[i] = static_cast<float>(.2 * std::sin(2 * pi * 173. * static_cast<double>(i) / sample_rate)) + .4f * input_l[i];
    const auto worst_after = [](std::span<const float> a, std::span<const float> b, std::size_t from) {
        double worst = 0;
        for (std::size_t i = from; i < a.size(); ++i) worst = std::max(worst, std::abs(static_cast<double>(a[i]) - b[i]));
        return worst;
    };
    for (const double time_ms : {321.3, 251.7}) {
        for (const bool automate_mix : {true, false}) {
            const double old_mix = 25., old_feedback = 60.;
            const double new_mix = automate_mix ? 47. : old_mix;
            const double new_feedback = automate_mix ? old_feedback : 33.;
            const DeviceState old{"kj.delay", 2, {{"feedback", old_feedback}, {"mix", old_mix}, {"sync", std::int32_t{0}}, {"time", time_ms}}};
            const auto migrated = devices().effective_effect(old);
            auto effect = provider().create_processor(migrated, {sample_rate, 256, 2, true});
            (void)effect->activate();
            effect->reset();
            REQUIRE(effect->deliver(automate_mix ? "mix" : "feedback", automate_mix ? new_mix : new_feedback));
            Signal left = input_l, right = input_r;
            for (std::size_t at = 0; at < left.size(); at += 256) {
                const auto count = std::min<std::size_t>(256, left.size() - at);
                effect->process({at, {}, 120'000, 4, 4, false}, {}, std::span(left).subspan(at, count), std::span(right).subspan(at, count));
            }
            Signal old_left = input_l, old_right = input_r;
            LegacyDelay reference;
            reference.mix = new_mix;
            reference.feedback = new_feedback;
            reference.time_ms = time_ms;
            reference.run(sample_rate, old_left, old_right, 256, nullptr);
            const auto from = static_cast<std::size_t>(sample_rate * .2);
            const auto diff = std::max(worst_after(left, old_left, from), worst_after(right, old_right, from));
            const auto error_db = 20 * std::log10(std::max(diff, 1e-12) / .3);
            INFO("time " << time_ms << " automate " << (automate_mix ? "mix" : "feedback") << " diff " << diff << " (" << error_db << " dB)");
            CHECK(diff < 1e-4);
        }
    }
}

TEST_CASE("Delay crossfade keeps a continuous Time drag and automation click-free", "[audio][delay]") {
    const auto tone = sine(rate, 200, .5, 2.2);
    const auto state = configured({{"mix", 100.}, {"feedback", 45.}, {"time", 250.}});
    const auto worst = [](std::span<const float> samples) {
        double result = 0;
        for (std::size_t i = 1; i < samples.size(); ++i)
            result = std::max(result, std::abs(static_cast<double>(samples[i]) - samples[i - 1]));
        return result;
    };
    // A knob drag updates Time at every block while moving it from 250 to 450 ms over half a second.
    const auto dragged = run(state, tone, tone, 256, nullptr, rate, [](RetainedProcessor& effect, std::size_t at) {
        const auto part = std::min(1., static_cast<double>(at) / (static_cast<double>(rate) * .5));
        effect.deliver("time", 250. + 200. * part);
    });
    const auto dragged_step = worst(dragged.left);
    INFO("drag worst step " << dragged_step);
    CHECK(dragged_step < .06);
    // The same move through a Time automation lane at points every 32 frames.
    const auto time_index = static_cast<unsigned>(std::ranges::find(provider().parameters, "time", &ParameterDescriptor::id) -
                                                  provider().parameters.begin());
    auto effect = provider().create_processor(state, {rate, 256, 2, true});
    (void)effect->activate();
    effect->reset();
    Signal left = tone, right = tone;
    std::vector<ProcessorParameter> points;
    for (std::size_t at = 0; at < left.size(); at += 256) {
        const auto count = std::min<std::size_t>(256, left.size() - at);
        points.clear();
        for (std::size_t i = 0; i < count; i += parameter_point_frames) {
            const auto part = std::min(1., static_cast<double>(at + i) / (static_cast<double>(rate) * .5));
            points.push_back({static_cast<unsigned>(i), time_index, 250. + 200. * part});
        }
        ProcessorContext context{at, {}, 120'000, 4, 4, false};
        context.parameters = points;
        effect->process(context, {}, std::span(left).subspan(at, count), std::span(right).subspan(at, count));
    }
    const auto automated_step = worst(left);
    INFO("automation worst step " << automated_step);
    CHECK(automated_step < .06);
}

TEST_CASE("Delay parameters are discoverable, saved, automated and undone like the existing controls", "[contract][delay]") {
    const auto& catalog = devices();
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    const auto text = discovery.str();
    for (const auto* id : {"mix", "feedback", "time", "sync", "link", "time-right", "sync-right", "ping-pong", "width",
                           "low-cut", "high-cut", "mod-rate", "mod-depth", "saturation", "ducking", "time-mode"})
        CHECK(text.find("\"id\":\"" + std::string(id) + '"') != std::string::npos);
    CHECK(text.find("\"id\":\"feedback\",\"label\":\"Feedback\",\"type\":\"continuous\",\"unit\":\"%\",\"minimum\":0,\"maximum\":95") != std::string::npos);
    CHECK(text.find("\"id\":\"mod-depth\"") != std::string::npos);

    Session session(Project{"Delay", 120'000, 1, {}}, catalog);
    const auto setup = session.commit(0, std::array<Command, 1>{AddTrack{"Track"}}).state;
    const auto track = setup.project->tracks.front().id.value;
    const Command add[]{AddInsert{track, "kj.delay", 0}};
    const auto inserted = session.commit(setup.revision, add).state;
    const auto slot = inserted.project->tracks.front().inserts.front().id;
    std::istringstream batch("KJ-EDIT 1\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"feedback\" \"72%\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"link\" \"b:0\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"time-right\" \"380ms\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"ping-pong\" \"b:1\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"width\" \"150%\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"low-cut\" \"180hz\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"high-cut\" \"5khz\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"mod-rate\" \"1.2hz\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"mod-depth\" \"4ms\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"saturation\" \"30%\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"ducking\" \"25%\"\n"
        "inserts.set-parameter 1 " + std::to_string(slot.value) + " \"time-mode\" \"i:1\"\n"
        "automation.set 1 " + std::to_string(slot.value) + " \"feedback\" 0:20000,960:80000\n"
        "automation.set 1 " + std::to_string(slot.value) + " \"mod-depth\" 0:0,960:5000\n"
        "automation.set 1 " + std::to_string(slot.value) + " \"ducking\" 0:0,960:80000\n");
    const auto commands = read_batch(batch);
    const auto before = session.snapshot();
    const auto candidate = session.preview(before.revision, commands);
    const auto committed = session.commit(before.revision, commands);
    CHECK(*candidate.state.project == *committed.state.project);
    const auto& state = committed.state.project->tracks.front().inserts.front().state;
    CHECK(*device_value(state, "feedback") == ParameterValue{72.});
    CHECK(*device_value(state, "link") == ParameterValue{false});
    CHECK(*device_value(state, "time-right") == ParameterValue{380.});
    CHECK(*device_value(state, "ping-pong") == ParameterValue{true});
    CHECK(*device_value(state, "time-mode") == ParameterValue{std::int32_t{1}});
    CHECK(committed.state.project->tracks.front().automation.size() == 3);
    const auto undone = session.undo(committed.state.revision);
    CHECK(*undone.project == *before.project);
    const auto redone = session.redo(undone.revision);
    CHECK(*redone.project == *committed.state.project);
    std::stringstream saved;
    write_project(saved, *redone.project);
    CHECK(read_project(saved) == *redone.project);
    const std::array bad_mode{Command{SetInsertParameter{track, slot, "time-mode", 2.0}}};
    const std::array bad_feedback{Command{SetInsertParameter{track, slot, "feedback", 96.0}}};
    CHECK_THROWS_AS(session.commit(redone.revision, bad_mode), Error);
    CHECK_THROWS_AS(session.commit(redone.revision, bad_feedback), Error);
}
