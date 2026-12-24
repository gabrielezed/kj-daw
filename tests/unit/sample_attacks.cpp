// Slices at the hits of a drum loop (#183).
#include <kj/listening.hpp>
#include <kj/native/sampler.hpp>
#include <kj/sample_analysis.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <random>
#include <set>
#include <utility>

namespace {
using namespace kj;
constexpr unsigned rate = 48'000;

struct Drums {
    std::vector<float> audio;
    std::minstd_rand random{7};
    std::vector<std::uint64_t> hits;

    explicit Drums(double seconds) : audio(static_cast<std::size_t>(seconds * rate)) {}
    void add(double at, double gain, double length, const std::function<double(double)>& tone) {
        const auto first = static_cast<std::size_t>(at * rate), count = static_cast<std::size_t>(length * rate);
        for (std::size_t i = 0; i < count && first + i < audio.size(); ++i)
            audio[first + i] += static_cast<float>(gain * tone(static_cast<double>(i) / rate));
    }
    double noise() { return std::uniform_real_distribution<double>(-1, 1)(random); }
    void kick(double at, double gain) {
        add(at, gain, 0.25, [](double t) {
            return std::sin(2 * std::numbers::pi * (50 * t + 8 * (1 - std::exp(-t / 0.03)))) * std::exp(-t / 0.08);
        });
    }
    void snare(double at, double gain) {
        add(at, gain, 0.2, [&](double t) {
            return 0.6 * noise() * std::exp(-t / 0.05) + 0.4 * std::sin(2 * std::numbers::pi * 190 * t) * std::exp(-t / 0.04);
        });
    }
    void hat(double at, double gain) {
        double before = 0;
        add(at, gain, 0.08, [&](double t) {
            const auto now = noise();
            return (now - std::exchange(before, now)) * std::exp(-t / 0.02);
        });
    }
};

DeviceState run(const std::vector<float>& audio, std::string_view arguments) {
    const auto& provider = native::sampler();
    const DeviceCatalog catalog{{&provider}, provider.id};
    const auto state = catalog.defaults(provider.id);
    const std::array resources{ResolvedAudioAsset{"sample", rate, 1, audio, {}}};
    const auto& operation = provider_operation(provider, "detect-slices");
    const auto values = decode_operation_arguments(operation, arguments);
    return run_mutation(provider, operation, {state, resources, values});
}
std::vector<DeviceParameter> count(const std::vector<float>& audio, std::string_view arguments) {
    const auto& provider = native::sampler();
    const DeviceCatalog catalog{{&provider}, provider.id};
    const auto state = catalog.defaults(provider.id);
    const std::array resources{ResolvedAudioAsset{"sample", rate, 1, audio, {}}};
    const auto& operation = provider_operation(provider, "count-attacks");
    const auto values = decode_operation_arguments(operation, arguments);
    return run_query(provider, operation, {state, resources, values});
}
std::int32_t slices(const DeviceState& state) { return std::get<std::int32_t>(*device_value(state, "slices")); }

// Eight beats at 170 BPM: hats on eighths, kicks, snares and quieter ghost notes.
Drums eight_beats() {
    const auto step = 60.0 / 170 / 4;
    Drums drums(32 * step);
    for (int bar = 0; bar < 2; ++bar) {
        const auto at = [&](int k) { return (16 * bar + k) * step; };
        for (int k = 0; k < 16; k += 2) drums.hat(at(k), 0.15);
        for (const int k : {0, 2, 10, 11}) drums.kick(at(k), 0.8);
        for (const int k : {4, 12}) drums.snare(at(k), 0.8);
        for (const int k : {7, 9, 15}) drums.snare(at(k), 0.35);
    }
    return drums;
}

TEST_CASE("Loud separate drum hits give one slice each", "[unit][audio][sampler]") {
    for (const auto gain : {0.9, 0.02}) { // A quiet recording has the same hits.
        Drums drums(4);
        std::vector<double> hits;
        for (int i = 0; i < 16; ++i) {
            const auto at = 0.01 + 0.25 * i;
            hits.push_back(at * rate);
            if (i % 2) drums.snare(at, gain);
            else if (i % 4) drums.hat(at, gain / 2);
            else drums.kick(at, gain);
        }
        auto cuts = detect_sample_attacks({drums.audio, rate, 1, {0, drums.audio.size()}});
        std::erase_if(cuts, [](const auto& cut) { return cut.strength < 50; });
        REQUIRE(cuts.size() == hits.size());
        for (std::size_t i = 0; i < hits.size(); ++i) {
            INFO("hit " << i << " at " << hits[i] << " cut at " << cuts[i].frame);
            CHECK(static_cast<double>(cuts[i].frame) <= hits[i] + rate * 0.001);
            CHECK(static_cast<double>(cuts[i].frame) >= hits[i] - rate * 0.005);
        }
        // The first hit lies at the start of the region, where a slice begins anyway.
        CHECK(slices(run(drums.audio, "none")) == 16);
    }
}

TEST_CASE("The slices of a drum break match the onsets analysis", "[unit][audio][sampler]") {
    const auto drums = eight_beats();
    std::vector<std::int16_t> pcm;
    for (const auto sample : drums.audio) pcm.push_back(static_cast<std::int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767)));
    const auto& analyzer = listening_analyzer("onsets");
    auto accumulator = analyzer.begin(rate, 1);
    accumulator->feed(pcm);
    const auto heard = accumulator->finish();
    const auto onsets = analyzer.events(heard.get(), {0, pcm.size()}, pcm.size());
    REQUIRE(onsets.size() >= 16);
    const auto cuts = detect_sample_attacks({drums.audio, rate, 1, {0, drums.audio.size()}});
    // Onsets are within 15 ms of the hit and cuts at most 5 ms before it.
    for (const auto onset : onsets) {
        INFO("onset at " << onset);
        CHECK(std::ranges::any_of(cuts, [&](const auto& cut) {
            return std::abs(static_cast<double>(cut.frame) - static_cast<double>(onset)) <= 0.020 * rate;
        }));
    }
    CHECK(slices(run(drums.audio, "sensitivity=f:75")) >= 16);
}

TEST_CASE("Sensitivity and minimum peak choose among the same hits", "[unit][audio][sampler]") {
    const auto drums = eight_beats();
    std::int32_t before = 0;
    std::set<std::int32_t> counts;
    for (int sensitivity = 0; sensitivity <= 100; sensitivity += 5) {
        const auto found = std::get<std::int32_t>(count(drums.audio, "sensitivity=f:" + std::to_string(sensitivity))[0].value);
        CHECK(found >= before);
        counts.insert(before = found);
    }
    CHECK(counts.size() >= 5); // It matters over the whole range.
    // Older calls name only the peak.
    CHECK(slices(run(drums.audio, "threshold=f:0.1")) >= 8);
    CHECK(slices(run(drums.audio, "threshold=f:0.7")) < slices(run(drums.audio, "threshold=f:0.1")));

    const std::vector<float> silence(rate);
    CHECK_THROWS_AS(run(silence, "none"), Error);
    std::vector<float> tone(rate * 2);
    for (std::size_t i = 0; i < tone.size(); ++i) tone[i] = 0.3f * static_cast<float>(std::sin(2 * std::numbers::pi * 220 * static_cast<double>(i) / rate));
    CHECK_THROWS_AS(run(tone, "sensitivity=f:100"), Error);
}

TEST_CASE("The strongest 63 hits stay when there are more", "[unit][audio][sampler]") {
    Drums drums(10);
    for (int i = 0; i < 80; ++i) drums.snare(0.1 + 0.12 * i, i < 20 ? 0.05 : 0.8);
    const auto counted = count(drums.audio, "none");
    CHECK(std::get<std::int32_t>(counted[0].value) >= 78);
    CHECK(std::get<std::int32_t>(counted[1].value) == 64);
    CHECK(std::get<bool>(counted[2].value));
    CHECK(slices(run(drums.audio, "none")) == 64);
    CHECK_FALSE(std::get<bool>(count(eight_beats().audio, "none")[2].value));
}
} // namespace
