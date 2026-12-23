#include <kj/listening.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <numbers>
#include <random>
#include <sstream>

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;

constexpr unsigned rate = 48'000;

struct Part {
    double seconds, left_dbfs, right_dbfs, frequency = 1000, phase = 0;
    bool invert_right = false;
};

std::int16_t pcm(double value) { return static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0, 1.0) * 32767)); }

OfflineAudio sines(std::initializer_list<Part> parts) {
    OfflineAudio audio{rate, {}, {}, true};
    for (const auto& part : parts) {
        const auto frames = static_cast<std::size_t>(part.seconds * rate);
        const auto l = std::pow(10.0, part.left_dbfs / 20), r = std::pow(10.0, part.right_dbfs / 20);
        for (std::size_t i = 0; i < frames; ++i) {
            const auto x = std::sin(2 * std::numbers::pi * part.frequency * static_cast<double>(i) / rate + part.phase);
            audio.stereo.push_back(pcm(l * x));
            audio.stereo.push_back(pcm((part.invert_right ? -r : r) * x));
        }
    }
    return audio;
}

std::optional<double> value(const std::vector<Measure>& measures, std::string_view name) {
    const auto found = std::ranges::find(measures, name, &Measure::name);
    REQUIRE(found != measures.end());
    return found->value;
}

ListeningResult run(const OfflineAudio& audio, std::string_view analyzers, std::span<const ListeningSegment> segments = {}) {
    return listen(audio, parse_listening_analyzers(analyzers), segments);
}

} // namespace

TEST_CASE("Listening loudness matches the BS.1770 calibration tone and EBU gating cases", "[audio]") {
    // EBU Tech 3341 case 1: a 1 kHz stereo sine at -23 dBFS reads -23.0 LUFS.
    auto result = run(sines({{20, -23, -23}}), "loudness");
    CHECK_THAT(*value(result.whole, "loudness.integratedLufs"), WithinAbs(-23, 0.1));
    CHECK_THAT(*value(result.whole, "loudness.momentaryMaxLufs"), WithinAbs(-23, 0.1));
    CHECK_THAT(*value(result.whole, "loudness.shortTermMaxLufs"), WithinAbs(-23, 0.1));
    CHECK_THAT(*value(result.whole, "loudness.samplePeakDbfs"), WithinAbs(-23, 0.05));
    CHECK_THAT(*value(result.whole, "loudness.rmsDbfs"), WithinAbs(-26.01, 0.05));
    CHECK_THAT(*value(result.whole, "loudness.crestDb"), WithinAbs(3.01, 0.05));
    CHECK_THAT(*value(result.whole, "loudness.loudnessRangeLu"), WithinAbs(0, 0.1));

    // EBU Tech 3341 case 3: -36, -23 and -36 dBFS; the relative gate removes the quiet parts.
    result = run(sines({{10, -36, -36}, {60, -23, -23}, {10, -36, -36}}), "loudness");
    CHECK_THAT(*value(result.whole, "loudness.integratedLufs"), WithinAbs(-23, 0.1));

    // EBU Tech 3342 cases 1 and 2: loudness range of two levels.
    result = run(sines({{20, -20, -20}, {20, -30, -30}}), "loudness");
    CHECK_THAT(*value(result.whole, "loudness.loudnessRangeLu"), WithinAbs(10, 1));
    result = run(sines({{20, -20, -20}, {20, -15, -15}}), "loudness");
    CHECK_THAT(*value(result.whole, "loudness.loudnessRangeLu"), WithinAbs(5, 1));
}

TEST_CASE("Listening true peak finds inter-sample peaks that sample peak misses", "[audio]") {
    // A quarter-rate sine sampled at 45 degrees never lands on its crest: samples read 3 dB low.
    const auto result = run(sines({{2, -6.0206, -6.0206, rate / 4.0, std::numbers::pi / 4}}), "loudness");
    CHECK_THAT(*value(result.whole, "loudness.samplePeakDbfs"), WithinAbs(-9.03, 0.05));
    CHECK_THAT(*value(result.whole, "loudness.truePeakDbtp"), WithinAbs(-6.02, 0.3));
}

TEST_CASE("Listening reports null for silence and rejects bad requests", "[audio]") {
    OfflineAudio silence{rate, {}, std::vector<std::int16_t>(rate * 4, 0), true};
    const auto result = run(silence, "all");
    CHECK_FALSE(value(result.whole, "loudness.integratedLufs"));
    CHECK_FALSE(value(result.whole, "loudness.truePeakDbtp"));
    CHECK_FALSE(value(result.whole, "bands.mid"));
    CHECK_FALSE(value(result.whole, "bands.centroidHz"));
    CHECK_FALSE(value(result.whole, "stereo.correlation"));
    // Compared as a bool: Catch2's string_view printer is not linked in every configuration.
    const bool all_in_order = result.analyzers == std::vector<std::string_view>{"loudness", "bands", "stereo", "transients", "onsets"};
    CHECK(all_in_order);

    CHECK_THROWS_AS(parse_listening_analyzers("loudness,nope"), Error);
    CHECK_THROWS_AS(parse_listening_analyzers("loudness,loudness"), Error);
    CHECK_THROWS_AS(parse_listening_analyzers(""), Error);
    OfflineAudio mono{rate, std::vector<std::int16_t>(rate, 1000)};
    CHECK_THROWS_AS(run(mono, "stereo"), Error);
    CHECK_NOTHROW(run(mono, "loudness,bands"));
    const ListeningSegment outside{{0, silence.frame_count() + 1}, 0, 1, 1};
    CHECK_THROWS_AS(run(silence, "loudness", std::span(&outside, 1)), Error);
}

TEST_CASE("Listening bands place a tone in its named band at full-scale-sine level", "[audio]") {
    const auto result = run(sines({{4, -6, -6, 700}}), "bands");
    CHECK_THAT(*value(result.whole, "bands.mid"), WithinAbs(-6, 0.2));
    CHECK(*value(result.whole, "bands.bass") < -60);
    CHECK(*value(result.whole, "bands.air") < -60);
    CHECK_THAT(*value(result.whole, "bands.centroidHz"), WithinAbs(700, 15));
    // A low tone tilts the spectrum down toward the highs.
    CHECK(*value(run(sines({{4, -6, -6, 80}}), "bands").whole, "bands.tiltDbPerOctave") < 0);
}

TEST_CASE("Listening stereo tells mono, inverted and decorrelated material apart", "[audio]") {
    auto result = run(sines({{4, -12, -12, 440}}), "stereo");
    CHECK_THAT(*value(result.whole, "stereo.correlation"), WithinAbs(1, 1e-3));
    CHECK_THAT(*value(result.whole, "stereo.width"), WithinAbs(0, 1e-3));
    CHECK_THAT(*value(result.whole, "stereo.monoLossLu"), WithinAbs(0, 0.01));
    CHECK_THAT(*value(result.whole, "stereo.midDb"), WithinAbs(-12, 0.05));
    CHECK_FALSE(value(result.whole, "stereo.sideDb"));
    CHECK_THAT(*value(result.whole, "stereo.correlation.mid"), WithinAbs(1, 1e-3));

    result = run(sines({{4, -12, -12, 440, 0, true}}), "stereo");
    CHECK_THAT(*value(result.whole, "stereo.correlation"), WithinAbs(-1, 1e-3));
    CHECK_THAT(*value(result.whole, "stereo.width"), WithinAbs(1, 1e-3));
    CHECK_FALSE(value(result.whole, "stereo.monoLossLu")); // Cancels completely.

    OfflineAudio noise{rate, {}, {}, true};
    std::mt19937 random(7);
    std::normal_distribution<double> gauss(0, 0.1);
    for (unsigned i = 0; i < rate * 4; ++i) {
        noise.stereo.push_back(pcm(gauss(random)));
        noise.stereo.push_back(pcm(gauss(random)));
    }
    result = run(noise, "stereo");
    CHECK_THAT(*value(result.whole, "stereo.correlation"), WithinAbs(0, 0.02));
    CHECK_THAT(*value(result.whole, "stereo.monoLossLu"), WithinAbs(3.01, 0.1));
    CHECK_THAT(*value(result.whole, "stereo.width"), WithinAbs(0.5, 0.02));
}

TEST_CASE("Listening segments measure their own ranges and comparisons report deltas", "[audio]") {
    const auto a = sines({{4, -20, -20}, {4, -30, -30}});
    const auto b = sines({{4, -18, -18}, {4, -30, -30}});
    const std::vector<ListeningSegment> segments{{{0, 4 * rate}, 0, 3840, 1}, {{4 * rate, 8 * rate}, 3840, 7680, 2}};
    const auto first = run(a, "loudness", segments), second = run(b, "loudness", segments);
    REQUIRE(first.segments.size() == 2);
    CHECK_THAT(*value(first.segments[0], "loudness.integratedLufs"), WithinAbs(-20, 0.1));
    CHECK_THAT(*value(first.segments[1], "loudness.integratedLufs"), WithinAbs(-30, 0.1));
    CHECK_THAT(*value(first.segments[0], "loudness.loudnessRangeLu"), WithinAbs(0, 0.1));

    std::ostringstream out;
    write_listening_comparison(out, first, segments, second, segments);
    const auto text = out.str();
    CHECK(text.find("\"segmentsAligned\":true") != std::string::npos);
    CHECK(text.find("\"bar\":2") != std::string::npos);
    const auto delta = text.substr(text.find("\"delta\""));
    // The second bar is identical in both renders.
    CHECK(delta.find("\"bar\":2,\"startFrame\":\"192000\",\"endFrame\":\"384000\",\"measures\":{\"loudness.integratedLufs\":0,") !=
          std::string::npos);
    CHECK(delta.find("-0,") == std::string::npos);

    std::ostringstream analyzers;
    write_listening_analyzers(analyzers);
    CHECK(analyzers.str().find("\"name\":\"stereo.monoLossLu\"") != std::string::npos);
    CHECK(analyzers.str().find("\"requiresStereo\":true") != std::string::npos);
}

TEST_CASE("Listening stems report band contribution and pair balance", "[audio]") {
    const auto mix = run(sines({{4, -6, -6, 700}}), "bands");
    std::vector<ListeningStem> stems{{1, "Low", run(sines({{4, -12, -12, 80}}), "bands")},
                                     {2, "High", run(sines({{4, -6, -6, 700}}), "bands")}};
    std::ostringstream out;
    write_listening_stems(out, mix, stems, {});
    const auto text = out.str();
    CHECK(text.find("\"track\":2,\"name\":\"High\"") != std::string::npos);
    CHECK(text.find("\"contributionDb\":{\"sub\"") != std::string::npos);
    CHECK(text.find("\"mid\":0,") != std::string::npos); // The High stem is the whole mix in its band.
    CHECK(text.find("\"pairs\":[{\"a\":1,\"b\":2,\"balanceDb\":{") != std::string::npos);
    std::ostringstream loudness_only;
    write_listening_stems(loudness_only, run(sines({{1, -6, -6}}), "loudness"), {}, {});
    CHECK(loudness_only.str().ends_with("\"stems\":[],\"pairs\":[]}"));
}

TEST_CASE("Listening streams give the same result for any chunking", "[audio]") {
    OfflineAudio noise{rate, {}, {}, true};
    std::mt19937 random(11);
    std::normal_distribution<double> gauss(0, 0.2);
    for (unsigned i = 0; i < rate * 5; ++i) {
        noise.stereo.push_back(pcm(gauss(random)));
        noise.stereo.push_back(pcm(gauss(random) * 0.5));
    }
    const auto analyzers = parse_listening_analyzers("all");
    const auto whole = listen(noise, analyzers, {});
    ListeningStream stream(analyzers, rate, 2);
    const std::span<const std::int16_t> samples(noise.stereo);
    for (std::size_t at = 0, step = 2; at < samples.size(); at += step, step = step * 3 % 20000 + 2)
        stream.feed(samples.subspan(at, std::min(step, samples.size() - at)));
    const auto chunked = stream.finish({});
    REQUIRE(chunked.whole.size() == whole.whole.size());
    for (std::size_t i = 0; i < whole.whole.size(); ++i) {
        INFO(whole.whole[i].name);
        REQUIRE(chunked.whole[i].value.has_value() == whole.whole[i].value.has_value());
        if (whole.whole[i].value) CHECK_THAT(*chunked.whole[i].value, WithinAbs(*whole.whole[i].value, 1e-9));
    }
    CHECK_THROWS_AS(ListeningStream(analyzers, rate, 2).finish({}), Error);
    ListeningStream odd(analyzers, rate, 2);
    CHECK_THROWS_AS(odd.feed(samples.first(3)), Error);
}

TEST_CASE("Transient estimates attribute a stereo hit once across adjacent ranges", "[audio]") {
    OfflineAudio audio{rate, {}, std::vector<std::int16_t>(rate * 2), true};
    audio.stereo[0] = 32000;
    audio.stereo[2] = 31000;
    audio.stereo[rate + 1] = -32768;
    audio.stereo[rate + rate / 2] = 300;
    const ListeningSegment ranges[]{{{0, rate / 2}, 0, 1, 1}, {{rate / 2, rate}, 1, 2, 2}};
    const auto heard = run(audio, "transients", ranges);
    CHECK(value(heard.whole, "transients.count") == 2);
    for (const auto& segment : heard.segments) {
        CHECK(value(segment, "transients.count") == 1);
        CHECK(value(segment, "transients.perSecond") == 2);
    }
}

TEST_CASE("Listening loudness excludes incomplete trailing sub-blocks from gating windows", "[audio]") {
    // 4.0 s steady -23 dBFS stereo sine followed by an incomplete 2 ms (96-frame) tail at -3 dBFS.
    // Per ITU-R BS.1770-4 and EBU Tech 3341, gating blocks must be complete 400 ms / 3 s windows;
    // the 2 ms tail must not be overweighted as a full 100 ms block, while peak meters still catch it.
    auto audio = sines({{4.0, -23, -23}});
    const double loud = std::pow(10.0, -3.0 / 20.0);
    for (unsigned i = 0; i < 96; ++i) {
        const double x = std::sin(2 * std::numbers::pi * 1000.0 * static_cast<double>(i) / rate);
        audio.stereo.push_back(pcm(loud * x));
        audio.stereo.push_back(pcm(loud * x));
    }
    const auto result = run(audio, "loudness");
    CHECK_THAT(*value(result.whole, "loudness.integratedLufs"), WithinAbs(-23.0, 0.1));
    CHECK_THAT(*value(result.whole, "loudness.momentaryMaxLufs"), WithinAbs(-23.0, 0.1));
    CHECK_THAT(*value(result.whole, "loudness.shortTermMaxLufs"), WithinAbs(-23.0, 0.1));
    CHECK_THAT(*value(result.whole, "loudness.samplePeakDbfs"), WithinAbs(-3.0, 0.1));
    CHECK_THAT(*value(result.whole, "loudness.truePeakDbtp"), WithinAbs(-3.0, 0.2));
}
