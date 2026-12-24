// ADR-065: automation of retained instruments arrives as points on a fixed grid of arrangement frames.
#include <kj/composition.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <algorithm>
#include <memory>
#include <numeric>

// Defined with the replaced operator new in wave_synth_engine.cpp.
void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;

struct Point { std::uint64_t frame; unsigned index; double value; };
std::vector<Point> received;
int named{};

class Probe final : public RetainedProcessor {
public:
    bool deliver(std::string_view, ParameterValue) override { ++named; return true; }
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext context, std::span<const ProcessorEvent>, std::span<float> left, std::span<float>) noexcept override {
        unsigned last = 0;
        for (const auto& point : context.parameters) {
            CHECK((point.offset >= last && point.offset < left.size()));
            last = point.offset;
            received.push_back({context.frame + point.offset, point.index, point.value});
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

constexpr ParameterDescriptor probe_parameters[]{
    {"mode", "Mode", "", ParameterKind::integer, 0, 1, 1, std::int32_t{0}},
    {"level", "Level", "%", ParameterKind::continuous, 0, 100, 0, 50.0, {}, {}, {}, {}, {}, {}, true, ParameterScale::linear},
    {"cutoff", "Cutoff", "Hz", ParameterKind::continuous, 100, 10'000, 0, 1'000.0, {}, {}, {}, {}, {}, {}, true, ParameterScale::logarithmic}};

const InstrumentProvider& probe(bool timed) {
    static const auto make = [](bool points) {
        InstrumentProvider provider{};
        provider.id = "test.probe";
        provider.name = "Probe";
        provider.schema = 1;
        provider.parameters = probe_parameters;
        provider.create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Probe>(); };
        provider.timed_parameters = points;
        return provider;
    };
    static const InstrumentProvider with = make(true), without = make(false);
    return timed ? with : without;
}

Project song(std::vector<Automation> automation, std::string type, std::int64_t length = 960) {
    Track track{{1}, "Track", {{{2}, "Phrase", {}, {length}, {1}}}, {std::move(type), 1}};
    track.automation = std::move(automation);
    return {"Automation", 120'000, 4, {track}, {{{1}, "Notes", {length}, {{{3}, {{0}, {length}, 48, 100}}}}}, 2};
}
Automation lane(std::string_view parameter, std::vector<AutomationPoint> points) {
    return {{}, std::string(instrument_lane_prefix) + std::string(parameter), std::move(points)};
}

std::vector<float> play(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t first, std::uint64_t frames, std::size_t host) {
    auto scratch = std::make_unique<MixScratch>();
    std::vector<float> out(frames), other(frames);
    for (std::uint64_t at = 0; at < frames; at += host) {
        // The transport divides a host block larger than this one.
        for (std::size_t part = 0; part < std::min<std::uint64_t>(host, frames - at); part += playback_block) {
            const auto count = std::min({playback_block, host - part, static_cast<std::size_t>(frames - at - part)});
            REQUIRE(mix_stereo(plan, mix, first + at + part, std::span(out).subspan(at + part, count),
                               std::span(other).subspan(at + part, count), *scratch));
        }
    }
    return out;
}
} // namespace

TEST_CASE("Automation points of an instrument lie on a fixed grid", "[unit][automation]") {
    const DeviceCatalog catalog{{&probe(true)}, "test.probe"};
    const auto project = song({lane("cutoff", {{{0}, 100'000}, {{960}, 10'000'000}}), lane("level", {{{0}, 0}, {{960}, 100'000}})}, "test.probe");
    const auto plan = prepare_playback(project, 48'000, catalog);
    const auto mix = prepare_mix(project, plan, true);
    received.clear();
    named = 0;
    play(plan, mix, 0, 4'800, 100);
    CHECK(named == 0);
    REQUIRE(received.size() == 300);
    for (std::size_t i = 0; i < received.size(); ++i) {
        const auto position = static_cast<double>(i / 2 * 32) / 24'000;
        CHECK(received[i].frame == i / 2 * 32);
        CHECK(received[i].index == i % 2 + 1);
        CHECK(std::abs(received[i].value - (i % 2 ? 100 * std::pow(100, position) : 100 * position)) < 0.01);
    }

    // A start between two points gets the value there, then the grid continues.
    received.clear();
    play(plan, mix, 12'010, 64, 64);
    REQUIRE(received.size() == 6);
    CHECK((received[0].frame == 12'010 && received[2].frame == 12'032 && received[4].frame == 12'064));
    CHECK(std::abs(received[0].value - 100 * 12'010.0 / 24'000) < 0.01);

    // A level lane sends nothing more until it moves.
    const auto held = song({lane("level", {{{0}, 30'000}, {{480}, 30'000}, {{960}, 100'000}})}, "test.probe");
    const auto held_plan = prepare_playback(held, 48'000, catalog);
    const auto held_mix = prepare_mix(held, held_plan, true);
    received.clear();
    play(held_plan, held_mix, 0, 12'100, 256);
    REQUIRE(received.size() > 1);
    CHECK((received[0].frame == 0 && received[1].frame == 12'032));

    // An instrument that does not opt in keeps one delivery by name per block.
    const DeviceCatalog plain{{&probe(false)}, "test.probe"};
    const auto plain_plan = prepare_playback(project, 48'000, plain);
    const auto plain_mix = prepare_mix(project, plain_plan, true);
    received.clear();
    play(plain_plan, plain_mix, 0, 2'560, 256);
    CHECK(received.empty());
    CHECK(named == 20);
}

TEST_CASE("A Wave Synth sweep does not depend on the host block", "[unit][automation][wave-synth]") {
    const auto catalog = make_application_devices();
    std::vector<Automation> lanes{lane("filter-cutoff", {{{0}, 200'000}, {{400}, 12'000'000}, {{960}, 300'000}}),
                                  lane("level", {{{0}, -20'000}, {{960}, 0}}), lane("osc1-pan", {{{0}, -100'000}, {{960}, 100'000}})};
    const auto automatic = catalog.find("kj.wave-synth");
    REQUIRE(automatic);
    SECTION("three lanes") {}
    SECTION("20 lanes") {
        for (const auto& parameter : automatic->parameters) {
            if (lanes.size() == 20) break;
            if (!automatable_instrument_parameter(*automatic, parameter) ||
                std::ranges::any_of(lanes, [&](const auto& item) { return instrument_parameter(item) == parameter.id; })) continue;
            const auto value = std::get<double>(parameter.initial);
            const auto away = parameter.maximum - value > value - parameter.minimum ? parameter.maximum : parameter.minimum;
            lanes.push_back(lane(parameter.id, {{{0}, automation_encode(parameter, value)},
                                                {{960}, automation_encode(parameter, std::midpoint(value, away))}}));
        }
        REQUIRE(lanes.size() == 20);
    }
    auto project = song(std::move(lanes), "kj.wave-synth", 960);
    project.tracks.front().instrument = catalog.defaults("kj.wave-synth");
    for (auto& parameter : project.tracks.front().instrument.parameters)
        if (parameter.id == "filter-type") parameter.value = std::int32_t{2};
    const auto render = [&](std::uint64_t first, std::size_t host) {
        const auto plan = prepare_playback(project, 48'000, catalog);
        const auto mix = prepare_mix(project, plan, true);
        return play(plan, mix, first, 24'000 - first, host);
    };
    const auto reference = render(0, 256);
    CHECK(std::ranges::any_of(reference, [](float v) { return std::abs(v) > 0.01f; }));
    for (const std::size_t host : {32u, 64u, 128u, 512u, 100u, 7u}) {
        const auto other = render(0, host);
        INFO("host block " << host);
        CHECK(std::ranges::mismatch(reference, other).in1 - reference.begin() == std::ssize(reference));
    }

    // Neither the values nor the parts of a block need memory.
    const auto plan = prepare_playback(project, 48'000, catalog);
    const auto mix = prepare_mix(project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, playback_block> left{}, right{};
    bool ok = true;
    begin_allocation_count();
    for (std::uint64_t at = 0; at < 24'000; at += left.size()) ok &= mix_stereo(plan, mix, at, left, right, *scratch);
    CHECK(end_allocation_count() == 0);
    CHECK(ok);
}
