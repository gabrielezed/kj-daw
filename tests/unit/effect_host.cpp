// ADR-067: effects that are edited in place, follow automation points and publish readings.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <memory>
#include <sstream>
#include <thread>

namespace {
using namespace kj;

struct Heard { std::uint64_t frame; SlotId slot; unsigned index; double value; };
std::vector<Heard> heard;
int named{};

struct Probe final : RetainedProcessor {
    explicit Probe(const DeviceState& state) : tag(std::get<std::int32_t>(device_value(state, "tag") ? *device_value(state, "tag") : ParameterValue{std::int32_t{0}})) {}
    bool deliver(std::string_view, ParameterValue) override { ++named; return true; }
    ProcessorTiming activate() override { return {static_cast<unsigned>(tag == 2 ? 100 : 0), 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext context, std::span<const ProcessorEvent>, std::span<float> left, std::span<float>) noexcept override {
        unsigned last = 0;
        for (const auto& point : context.parameters) {
            CHECK((point.offset >= last && point.offset < left.size()));
            last = point.offset;
            heard.push_back({context.frame + point.offset, {static_cast<std::uint64_t>(tag)}, point.index, point.value});
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
    int tag;
};

constexpr ParameterDescriptor parameters[]{
    {"tag", "Tag", "", ParameterKind::integer, 0, 9, 1, std::int32_t{0}, {}, {}, {}, {}, {}, {}, false},
    {"depth", "Depth", "%", ParameterKind::continuous, 0, 100, 0, 50.0, {}, {}, {}, {}, {}, {}, true, ParameterScale::linear},
    {"shape", "Shape", "%", ParameterKind::continuous, 0, 100, 0, 50.0, {}, {}, {}, {}, {}, {}, true, ParameterScale::linear}};
constexpr ReadingDescriptor readings[]{{"amount", "Amount", "dB", 0, 60, "How much the effect does."}};
constexpr ParameterDescriptor listening[]{{"difference", "Difference", "", ParameterKind::boolean, 0, 1, 1, false}};

InstrumentProvider probe() {
    InstrumentProvider provider{};
    provider.id = "test.probe-effect";
    provider.name = "Probe effect";
    provider.schema = 1;
    provider.parameters = parameters;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup) { return std::make_unique<Probe>(state); };
    provider.in_place_changes = provider.timed_parameters = true;
    provider.readings = readings;
    provider.listening = listening;
    return provider;
}
DeviceCatalog catalog(InstrumentProvider provider = probe()) {
    auto devices = make_application_devices();
    devices.admit_effect(std::make_shared<InstrumentProvider>(std::move(provider)));
    return devices;
}

Insert insert(const DeviceCatalog& devices, std::uint64_t id, std::int32_t tag) {
    Insert result;
    result.id = {id};
    result.state = devices.effect_defaults("test.probe-effect");
    result.type = result.state.type;
    for (auto& entry : result.state.parameters) if (entry.id == "tag") entry.value = tag;
    return result;
}
} // namespace

TEST_CASE("Automation points of an effect follow the position it hears", "[unit][automation][effects]") {
    const auto devices = catalog();
    Track track{{1}, "Track", {{{2}, "Phrase", {}, {960}, {1}}}, devices.defaults("kj.reference-sine")};
    // The second insert delays by 100 frames, so the third hears the arrangement 100 frames later.
    track.inserts = {insert(devices, 11, 1), insert(devices, 12, 2), insert(devices, 13, 3)};
    const std::vector<AutomationPoint> rise{{{0}, 0}, {{960}, 100'000}};
    track.automation = {{{13}, "shape", rise}, {{11}, "depth", rise}, {{13}, "depth", rise}};
    const Project project{"Effects", 120'000, 20, {track}, {{{1}, "Notes", {960}, {{{3}, {{0}, {960}, 48, 100}}}}}, 2};
    const auto run = [&](std::size_t host) {
        const auto plan = prepare_playback(project, 48'000, devices);
        const auto mix = prepare_mix(project, plan, true);
        auto scratch = std::make_unique<MixScratch>();
        std::array<float, playback_block> left{}, right{};
        heard.clear();
        named = 0;
        for (std::uint64_t at = 0; at < 9'600; at += host) {
            const auto count = std::min<std::size_t>(host, 9'600 - at);
            REQUIRE(mix_stereo(plan, mix, at, std::span(left).first(count), std::span(right).first(count), *scratch));
        }
        CHECK(named == 0);
        std::ranges::stable_sort(heard, {}, [](const Heard& point) { return std::tuple(point.slot.value, point.frame, point.index); });
        return heard;
    };
    const auto points = run(256);
    std::array<std::uint64_t, 4> count{};
    for (const auto& point : points) {
        ++count[point.slot.value];
        CHECK(point.frame % 32 == 0);
        CHECK(std::abs(point.value - 100 * static_cast<double>(point.frame) / 24'000) < 0.01);
    }
    CHECK(count == std::array<std::uint64_t, 4>{0, 300, 0, 2 * 297}); // 9,500 frames reach the third insert.
    for (const std::size_t host : {32u, 7u, 100u, 200u}) {
        const auto other = run(host);
        INFO("host block " << host);
        CHECK(std::ranges::equal(points, other, [](const Heard& a, const Heard& b) {
            return a.frame == b.frame && a.slot == b.slot && a.index == b.index && a.value == b.value;
        }));
    }
}

TEST_CASE("Running device capabilities are checked and discovered", "[unit][effects]") {
    const auto refused = [](auto change) {
        auto provider = probe();
        change(provider);
        CHECK_THROWS_AS(catalog(std::move(provider)), Error);
    };
    static constexpr ParameterDescriptor taken[]{{"depth", "Depth", "", ParameterKind::boolean, 0, 1, 1, false}};
    refused([](auto& provider) { provider.listening = taken; });
    refused([](auto& provider) { provider.in_place_changes = false; });
    static constexpr ReadingDescriptor empty[]{{"amount", "Amount", "dB", 1, 1}};
    refused([](auto& provider) { provider.readings = empty; });
    static constexpr auto moving = [] {
        auto parameter = parameters[1];
        parameter.restarts = true;
        return std::array{parameter};
    }();
    refused([](auto& provider) { provider.parameters = moving; });

    std::ostringstream out;
    const auto devices = catalog();
    write_device_description(out, devices, "test.probe-effect", 0, 10, {});
    CHECK(out.str().find("\"readings\":[{\"id\":\"amount\"") != std::string::npos);
    CHECK(out.str().find("\"rate\":\"32 frames\"") != std::string::npos);
}

TEST_CASE("Readings reach another thread whole or not at all", "[unit][effects]") {
    auto feed = std::make_unique<ReadingFeed>();
    CHECK_FALSE(feed->read(0));
    std::atomic<bool> done{};
    std::jthread audio([&] {
        for (int i = 0; i < 200'000; ++i) {
            const auto value = static_cast<float>(i);
            feed->publish(std::array{value, value, value});
        }
        done = true;
    });
    std::uint64_t whole = 0, torn = 0, next = 0;
    while (!done || next < feed->written()) {
        const auto written = feed->written();
        if (written > next + ReadingFeed::depth) next = written - ReadingFeed::depth;
        for (; next < written; ++next)
            if (const auto values = feed->read(next)) {
                ++whole;
                torn += (*values)[0] != static_cast<float>(next) || (*values)[2] != static_cast<float>(next);
            }
    }
    CHECK(whole > 0);
    CHECK(torn == 0);
    CHECK_FALSE(feed->read(0));
    CHECK(feed->read(199'999));
}
