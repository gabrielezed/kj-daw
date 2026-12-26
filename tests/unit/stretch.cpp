// CHOP-001 (#40, ADR-057): pitch and length of audio regions, independent or moving together.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/combine.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/stretch.hpp"

#include <cmath>
#include <fstream>
#include <functional>
#include <numbers>
#include <random>
#include <sstream>

using namespace kj;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

constexpr unsigned rate = 16'000;

std::shared_ptr<const AudioAssetContent> wave(std::size_t frames, unsigned channels, const std::function<double(std::size_t, unsigned)>& f) {
    const auto path = std::filesystem::current_path() / ("stretch-" + std::to_string(std::random_device{}()) + ".wav");
    std::string bytes = "RIFF";
    const auto number = [&](std::uint32_t v, int size) { for (int i = 0; i < size; ++i) bytes += static_cast<char>(v >> (8 * i)); };
    const auto data = static_cast<std::uint32_t>(frames * channels * 2);
    number(36 + data, 4);
    bytes += "WAVEfmt ";
    number(16, 4); number(1, 2); number(channels, 2); number(rate, 4); number(rate * channels * 2, 4); number(channels * 2, 2); number(16, 2);
    bytes += "data";
    number(data, 4);
    for (std::size_t i = 0; i < frames; ++i)
        for (unsigned c = 0; c < channels; ++c) number(static_cast<std::uint16_t>(std::lround(f(i, c) * 32767)), 2);
    std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    auto content = AssetMedia::import(path);
    std::filesystem::remove(path);
    return content;
}

std::shared_ptr<const AudioAssetContent> tone(double hz, std::size_t frames) {
    return wave(frames, 1, [=](std::size_t i, unsigned) { return 0.5 * std::sin(2 * std::numbers::pi * hz * static_cast<double>(i) / rate); });
}

AudioRegion window(std::uint64_t offset, std::uint64_t frames, std::uint32_t stretch, int pitch) {
    AudioRegion region{{1}, {1}, {0}, offset, frames};
    region.stretch = stretch;
    region.pitch = pitch;
    return region;
}

// Level of one frequency over the middle half of a mono signal, by correlation.
double level(const std::vector<float>& x, double hz) {
    double re = 0, im = 0;
    const auto from = x.size() / 4, to = x.size() * 3 / 4;
    for (auto i = from; i < to; ++i) {
        const auto a = 2 * std::numbers::pi * hz * static_cast<double>(i) / rate;
        const auto window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i - from) / static_cast<double>(to - from));
        re += static_cast<double>(x[i]) * window * std::cos(a);
        im += static_cast<double>(x[i]) * window * std::sin(a);
    }
    return 4 * std::hypot(re, im) / static_cast<double>(to - from);
}

Snapshot placed(Session& session, std::shared_ptr<const AudioAssetContent> content) {
    const auto frames = content->metadata().frames;
    auto state = session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Loop", std::move(content)}, AddTrack{"Audio"}}).state;
    return session.commit(state.revision, std::array<Command, 1>{AddAudioRegion{state.project->tracks[0].id, {1}, {0}, 0, frames}}).state;
}

const AudioRegion& only(const Snapshot& state) { return state.project->tracks[0].regions.at(0); }

} // namespace

TEST_CASE("CHOP-001 pitch and length change independently", "[audio][stretch]") {
    const auto content = tone(440, rate * 2);
    const auto longer = stretch_region(window(0, rate * 2, 1'500'000, 0), content);
    REQUIRE(longer);
    CHECK(longer->size() == rate * 3);
    CHECK_THAT(level(*longer, 440), WithinAbs(0.5, 0.05));

    const auto higher = stretch_region(window(0, rate * 2, unit_stretch, 700), content);
    REQUIRE(higher->size() == rate * 2);
    const auto fifth = 440 * std::pow(2.0, 7 / 12.0);
    CHECK_THAT(level(*higher, fifth), WithinAbs(0.5, 0.05));
    CHECK(level(*higher, 440) < 0.02);

    const auto both = stretch_region(window(0, rate * 2, 700'000, -500), content);
    CHECK(both->size() == rate * 2 * 7 / 10);
    CHECK_THAT(level(*both, 440 * std::pow(2.0, -5 / 12.0)), WithinAbs(0.5, 0.06));

    // Low notes show a detune first: 5 cents over 20 semitones of range.
    const auto low = tone(82.41, rate * 3);
    for (const int cents : {-700, -500, -300, 100, 400, 1200}) {
        INFO(cents);
        const auto moved = stretch_region(window(0, rate * 3, unit_stretch, cents), low);
        const auto wanted = 82.41 * std::pow(2.0, cents / 1200.0);
        CHECK(level(*moved, wanted) > level(*moved, wanted * std::pow(2.0, 5 / 1200.0)));
        CHECK(level(*moved, wanted) > level(*moved, wanted * std::pow(2.0, -5 / 1200.0)));
    }

    CHECK_FALSE(stretch_region(window(0, rate * 2, unit_stretch, 0), content));
}

TEST_CASE("CHOP-001 a tape speed change is plain resampling", "[audio][stretch]") {
    const auto content = tone(440, rate * 2);
    // An octave down reads the source at half speed: every other played frame is a source frame.
    const auto slow = stretch_region(window(4'000, 8'000, tape_stretch(-1200), -1200), content);
    REQUIRE(slow->size() == 16'000);
    for (std::size_t i = 0; i < 8'000; ++i) REQUIRE_THAT((*slow)[2 * i], WithinAbs(content->samples()[4'000 + i], 1e-4));
    CHECK_THAT(level(*slow, 220), WithinRel(0.5, 0.01));
    // An octave up must drop what no longer fits below the Nyquist frequency instead of folding it back.
    const auto high = tone(6'000, rate);
    const auto fast = stretch_region(window(0, rate, tape_stretch(1200), 1200), high);
    CHECK(level(*fast, 4'000) < 0.005);
}

TEST_CASE("CHOP-001 a hit stays where it was, also in very short chops", "[audio][stretch]") {
    const auto hit = [](std::size_t at) {
        return wave(rate, 1, [=](std::size_t i, unsigned) {
            return i < at ? 0.0 : 0.8 * std::exp(-static_cast<double>(i - at) / 300) * std::sin(static_cast<double>(i - at) * 0.4);
        });
    };
    const auto peak = [](const std::vector<float>& x) {
        const auto top = std::ranges::max_element(x, {}, [](float v) { return std::abs(v); });
        return static_cast<double>(top - x.begin());
    };
    const auto late = hit(6'000);
    for (const auto stretch : {500'000u, 800'000u, 1'333'333u, 2'000'000u}) {
        INFO(stretch);
        const auto result = stretch_region(window(0, rate, stretch, 0), late);
        // Within 12 ms: the analysis works on 120 ms blocks.
        CHECK_THAT(peak(*result), WithinAbs(6'000.0 * stretch / unit_stretch, rate * 0.012));
    }
    const auto start = hit(0);
    for (const std::uint64_t frames : {1, 7, 160, 1'600}) { // Down to one frame, and 10 and 100 ms.
        const auto result = stretch_region(window(0, frames, 1'500'000, 300), start);
        CHECK(result->size() == played_frames(frames, 1'500'000));
        CHECK(std::ranges::all_of(*result, [](float v) { return std::isfinite(v) && std::abs(v) < 1.5f; }));
    }
    const auto chop = stretch_region(window(0, 1'600, 1'500'000, 0), start);
    CHECK(std::abs(*std::ranges::max_element(*chop, {}, [](float v) { return std::abs(v); })) > 0.3f);
}

TEST_CASE("CHOP-001 stretched stereo keeps its sides and the same region its sound", "[audio][stretch]") {
    const auto left_only = wave(rate, 2, [](std::size_t i, unsigned c) { return c ? 0.0 : 0.5 * std::sin(static_cast<double>(i) * 0.2); });
    const auto region = window(0, rate, 1'250'000, 200);
    const auto a = stretch_region(region, left_only);
    float right = 0;
    for (std::size_t i = 1; i < a->size(); i += 2) right = std::max(right, std::abs((*a)[i]));
    CHECK(right < 1e-4f);
    CHECK(stretch_region(region, left_only) == a); // Cached.
    const auto again = wave(rate, 2, [](std::size_t i, unsigned c) { return c ? 0.0 : 0.5 * std::sin(static_cast<double>(i) * 0.2); });
    CHECK(*stretch_region(region, again) == *a);
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(stretch_region(window(0, rate, 1'260'000, 200), left_only, stop.get_token()), Error);
}

TEST_CASE("CHOP-001 editing, playback and storage follow the played length", "[contract][audio][persistence]") {
    Session session(Project{"Chops", 120'000, 1, {}});
    auto state = placed(session, tone(440, rate)); // One second, 1920 ticks.
    const auto id = only(state).id;
    const auto run = [&](const std::string& records) {
        std::istringstream in("KJ-EDIT 1\n" + records);
        state = session.commit(state.revision, read_batch(in)).state;
    };
    const auto text = std::to_string(id.value);
    run("audio-regions.set-time-pitch " + text + " 2000000 -300\n");
    CHECK(only(state).stretch == 2'000'000);
    CHECK(only(state).pitch == -300);
    CHECK(region_end(*state.project, only(state)).value == 3840);
    CHECK(playback_extent(*state.project).value == 3840);

    const DeviceCatalog devices{std::span<const InstrumentProvider* const>{}, {}};
    const auto plan = prepare_playback(*state.project, rate, devices);
    REQUIRE(plan.regions.size() == 1);
    CHECK(plan.frames == 2 * rate);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 4> left{}, right{};
    mix_stereo(plan, prepare_mix(*state.project, plan, true), 20'000, left, right, *scratch);
    CHECK(left[1] == (*plan.regions[0].prepared)[20'001]);

    std::stringstream wire;
    write_project(wire, *state.project);
    CHECK(read_project(wire) == *state.project);
    // Format 20 regions end before the two new fields.
    std::ostringstream plain;
    auto unchanged = *state.project;
    unchanged.tracks[0].regions[0].stretch = unit_stretch;
    unchanged.tracks[0].regions[0].pitch = 0;
    write_project(plain, unchanged);
    auto old = plain.str();
    old.replace(old.find("KJ-PROJECT 29"), 13, "KJ-PROJECT 20");
    std::istringstream before(old);
    CHECK(read_project(before) == unchanged);

    SECTION("a split divides the source behind the cut") {
        run("audio-regions.split " + text + " 960\n"); // A quarter of the played length.
        const auto& halves = state.project->tracks[0].regions;
        REQUIRE(halves.size() == 2);
        CHECK(halves[0].frames == rate / 4);
        CHECK(halves[1].offset == rate / 4);
        CHECK(halves[1].stretch == 2'000'000);
        CHECK(region_end(*state.project, halves[0]).value == 960);
        CHECK(region_end(*state.project, halves[1]).value == 3840);
    }
    SECTION("fades count played frames") {
        run("audio-regions.set-fades " + text + " 20000 12000\n");
        CHECK_THROWS_AS(run("audio-regions.set-fades " + text + " 20000 12001\n"), Error);
        run("audio-regions.set-time-pitch " + text + " 500000 0\n");
        CHECK(only(state).fade_in == 8'000);
        CHECK(only(state).fade_out == 0);
    }
    SECTION("speed moves both") {
        run("audio-regions.set-speed " + text + " 1200\n");
        CHECK(only(state).stretch == 500'000);
        CHECK(only(state).pitch == 1200);
        CHECK(region_end(*state.project, only(state)).value == 960);
    }
    SECTION("limits") {
        for (const auto* bad : {" 249999 0\n", " 4000001 0\n", " 1000000 2401\n", " 1000000 -2401\n"})
            CHECK_THROWS_AS(run("audio-regions.set-time-pitch " + text + bad), Error);
        CHECK_THROWS_AS(run("audio-regions.set-speed " + text + " 2401\n"), Error);
        CHECK(only(state).stretch == 2'000'000);
    }
    SECTION("undo restores, glue writes what was heard") {
        const auto glued = glue_regions(*state.project, state.project->tracks[0].regions);
        CHECK(glued.samples.size() == 2 * rate);
        CHECK_THAT(level(glued.samples, 440 * std::pow(2.0, -3 / 12.0)), WithinAbs(0.5, 0.05));
        state = session.undo(state.revision);
        CHECK(only(state).stretch == unit_stretch);
    }
}

TEST_CASE("CHOP-001 combining projects carries stretch, pitch and fades", "[contract]") {
    Session session(Project{"Chops", 120'000, 1, {}});
    const auto base = placed(session, tone(440, rate));
    const auto id = only(base).id;
    const auto theirs = session.commit(base.revision, std::array<Command, 2>{SetRegionTimePitch{id, 2'000'000, 500},
                                                                             SetRegionFades{id, 18'000, 9'000}}).state;
    const DeviceCatalog devices{std::span<const InstrumentProvider* const>{}, {}};
    const auto combined = combine_projects(*base.project, *base.project, *theirs.project, {}, devices);
    std::ostringstream plan;
    write_combine_plan(plan, combined);
    CHECK(plan.str().find("audio-regions.set-time-pitch") != std::string::npos);
    CHECK(combined.conflicts.empty());
    CHECK(combined.unsupported.empty());
}
