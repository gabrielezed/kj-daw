// ADR-103: how much of the audio callback each device uses, and renders that are refused before a plug-in starts.
#include <kj/device_load.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <kj/render_limits.hpp>
#include <kj/session.hpp>

#include "../providers/test_provider.hpp"
#include "../../modules/audio/production_render.hpp"
#include "transport/DeviceHosting.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>

void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;
using Catch::Approx;
constexpr std::int64_t bar = 3840;

int started{};

// Passes its input on after it has kept the processor busy for a while.
class Busy final : public RetainedProcessor {
public:
    Busy(std::chrono::microseconds time, unsigned delay) : work(time), latency(delay) { ++started; }
    ProcessorTiming activate() override { return {latency, 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {
        const auto until = std::chrono::steady_clock::now() + work;
        while (std::chrono::steady_clock::now() < until) {}
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    std::chrono::microseconds work;
    unsigned latency;
};

std::shared_ptr<const InstrumentProvider> busy(std::string_view id, int microseconds, bool isolated = false, unsigned latency = 0) {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = id;
    provider->name = "Busy";
    provider->schema = 1;
    provider->isolated_processing = isolated;
    provider->create_processor = [microseconds, latency](const DeviceState&, ProcessorSetup) {
        return std::make_unique<Busy>(std::chrono::microseconds(microseconds), latency);
    };
    return provider;
}

Project song(const DeviceCatalog& catalog, std::int64_t length) {
    return {"Load", 120'000, 100,
            {{{1}, "Pulse", {{{3}, "P", {0}, {length}, {1}}}, catalog.defaults("test.pulse")},
             {{2}, "Silent", {}, catalog.defaults("test.pulse")}},
            {{{1}, "Notes", {length}, {{{4}, {{0}, {length}, 60, 100}}}}}, 2};
}
void insert(const DeviceCatalog& catalog, std::vector<Insert>& chain, std::uint64_t slot, const std::string& type) {
    chain.push_back({{slot}, type, 0, false, catalog.effect_defaults(type)});
}
} // namespace

TEST_CASE("A load meter averages one second and remembers the worst callback for ten", "[unit][audio][load]") {
    constexpr std::uint64_t callback = 10'000'000; // 10 ms.
    LoadMeter meter;
    std::uint64_t at = 0;
    const auto play = [&](int count, std::uint64_t spent) {
        for (int i = 0; i < count; ++i) {
            meter.begin(++at, callback);
            meter.add(spent / 2);
            meter.begin(at, callback); // The next block of the same callback.
            meter.add(spent - spent / 2);
        }
    };
    CHECK_FALSE(meter.read());
    play(5, 1'000'000);
    CHECK_FALSE(meter.read());
    play(96, 1'000'000);
    REQUIRE(meter.read());
    CHECK(meter.read()->average == Approx(0.1));
    CHECK(meter.read()->worst == Approx(0.1));
    // One callback that takes too long, then a second without work.
    play(1, 12'000'000);
    play(110, 0);
    CHECK(meter.read()->average == Approx(0).margin(1e-6));
    CHECK(meter.read()->worst == Approx(1.2));
    play(1'000, 0);
    CHECK(meter.read()->worst == 0.0f);
}

TEST_CASE("A slow device shows a higher load than its neighbors", "[unit][audio][load]") {
    DeviceCatalog catalog{{&kj::test::pulse_fixture()}, "test.pulse"};
    catalog.admit_effect(busy("test.slow", 1'000));
    catalog.admit_effect(busy("test.quick", 0));
    auto project = song(catalog, 8 * bar);
    insert(catalog, project.tracks[0].inserts, 10, "test.quick");
    insert(catalog, project.tracks[0].inserts, 11, "test.slow");
    insert(catalog, project.master_inserts, 12, "test.quick");
    validate(project);

    constexpr unsigned rate = 48'000;
    constexpr std::size_t frames = 512; // Two blocks of the mix, 10.7 ms.
    ui::DeviceHosting hosts;
    std::shared_ptr<const PlaybackPlan> plan;
    MixPlan mix;
    const auto publish = [&] {
        hosts.observe(project, catalog);
        const auto requests = hosts.prepare(project, plan ? &mix : nullptr, rate);
        auto next = std::make_shared<const PlaybackPlan>(prepare_playback(project, rate, catalog, {}, false, nullptr, requests));
        mix = prepare_mix(project, *next, true);
        hosts.measure(mix, *next, project);
        plan = std::move(next);
        hosts.published(*plan, project);
    };
    auto scratch = std::make_unique<MixScratch>();
    std::uint64_t frame = 0;
    const auto play = [&](int callbacks) {
        std::array<float, frames> left{}, right{};
        begin_allocation_count();
        for (int i = 0; i < callbacks; ++i) {
            ++scratch->callback;
            scratch->available_nanos = std::uint64_t{frames} * 1'000'000'000 / rate;
            for (std::size_t at = 0; at < frames; at += playback_block, frame += playback_block)
                (void)mix_stereo(*plan, mix, frame, std::span(left).subspan(at, playback_block), std::span(right).subspan(at, playback_block), *scratch);
        }
        return end_allocation_count();
    };
    publish();
    CHECK(hosts.measured(project).empty());
    CHECK(play(30) == 0);

    const auto slow = hosts.load(1, {11}), quick = hosts.load(1, {10}), master = hosts.load(0, {12}), instrument = hosts.load(1, {});
    REQUIRE((slow && quick && master && instrument));
    // Two blocks of 1 ms in each callback of 10.7 ms. A busy machine can only make it more.
    CHECK(slow->average >= 0.18f);
    CHECK(slow->worst >= slow->average);
    CHECK(slow->average > 4 * quick->average);
    CHECK(slow->average > 4 * master->average);
    CHECK(slow->average > 4 * instrument->average);
    // The other track plays nothing, so its instrument does not run.
    CHECK_FALSE(hosts.load(2, {}));
    CHECK(hosts.measured(project).size() == 4);
    CHECK(hosts.measured(project).front().type == "test.quick");

    // A new schedule keeps the readings of the devices that stay. A bypassed one has none.
    project.tempos[0].milli_bpm = 100'000;
    project.tracks[0].inserts[0].bypass = true;
    publish();
    REQUIRE(hosts.load(1, {11}));
    CHECK(hosts.load(1, {11})->average == slow->average);
    CHECK_FALSE(hosts.load(1, {10}));
    // Offline work is not measured.
    scratch->available_nanos = 0;
    std::array<float, playback_block> left{}, right{};
    for (int i = 0; i < 50; ++i) (void)mix_stereo(*plan, mix, frame += playback_block, left, right, *scratch);
    CHECK(hosts.load(1, {11})->average == slow->average);
}

TEST_CASE("An oversized render is refused before any plug-in process starts", "[unit][audio][load]") {
    DeviceCatalog catalog{{&kj::test::pulse_fixture()}, "test.pulse"};
    catalog.admit_effect(busy("test.hosted", 0, true, 2'000));
    // Runs in this process, but on the terms of the host, like a plug-in that is not isolated.
    auto owned = std::make_shared<InstrumentProvider>(*busy("test.owned", 0));
    owned->affinity.clear = true;
    catalog.admit_effect(std::move(owned));
    constexpr std::int64_t length = 60 * bar; // 120 seconds.
    auto project = song(catalog, length);
    for (std::uint64_t i = 0; i < 8; ++i) {
        insert(catalog, project.tracks[0].inserts, 10 + i, i ? "test.hosted" : "test.owned");
        insert(catalog, project.master_inserts, 20 + i, "test.hosted");
    }
    validate(project);
    ProcessorDomain domain;
    constexpr unsigned rate = 192'000;
    const auto prepare = [&](std::int64_t first, std::int64_t last) {
        return prepare_production_render(project, {rate, TickRange{{first}, {last}}, true, &domain}, catalog, true, {});
    };
    for (const auto first : {std::int64_t{0}, 20 * bar}) {
        CAPTURE(first);
        started = 0;
        std::optional<RenderLimitError::Fit> fits;
        try {
            (void)prepare(first, length);
            FAIL("Expected a limit");
        } catch (const RenderLimitError& error) {
            // The later start leaves room for the effects, but not for the note as well.
            CHECK(error.limit == (first ? "noteFrames" : "processorFrames"));
            fits = error.fits;
        }
        CHECK(started == 0);
        REQUIRE(fits);
        CHECK(fits->start == first);
        CHECK(fits->end > first + 20 * bar);
        CHECK_NOTHROW(prepare(fits->start, fits->end));
        CHECK(started == 16);
    }
    // The effects of a bypassed chain are neither counted nor started (ADR-104).
    project.tracks[0].effects_bypass = project.master_effects_bypass = true;
    started = 0;
    CHECK_NOTHROW(prepare(0, 20 * bar));
    CHECK(started == 0);
}
