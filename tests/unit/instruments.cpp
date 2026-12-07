#include <kj/api.hpp>
#include <kj/analysis.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include "../test_devices.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <sstream>

namespace {
using kj::test::devices;

kj::DeviceState poly(std::int32_t shape = 1, std::int32_t level = 180, std::int32_t attack = 8,
                     std::int32_t decay = 120, std::int32_t sustain = 650, std::int32_t release = 160) {
    return {"kj.poly-synth", 1, {{"attack", attack}, {"decay", decay}, {"level", level},
        {"release", release}, {"sustain", sustain}, {"waveform", shape}}};
}

float sample_at(const kj::PreparedNote& note, std::uint64_t relative) {
    float sample{};
    note.add(relative, std::span(&sample, 1));
    return sample;
}

kj::Project test_project() {
    using namespace kj;
    return {"Instruments", 120'000, 6, {{{1}, "First", {{{2}, "Phrase", {}, {960}, {1}}}},
                                       {{3}, "Second", {{{4}, "Phrase", {}, {960}, {1}}}}},
            {{{1}, "Phrase", {960}, {{{5}, {{}, {960}, 69, 127}}}}}, 2};
}

} // namespace

TEST_CASE("Track instruments share notes and transact independently", "[unit][contract][persistence]") {
    using namespace kj;
    Session session(test_project(), devices());
    std::istringstream edit("KJ-EDIT 1\ntracks.set-instrument 1 1\ninstruments.set-parameter 1 0 2\n");
    const auto commands = read_batch(edit);
    const auto candidate = session.preview(0, commands);
    CHECK(std::string(devices().resolve(session.snapshot().project->tracks.front().instrument)->id) == "kj.reference-sine");
    CHECK(*device_value(candidate.state.project->tracks.front().instrument, "waveform") == ParameterValue{std::int32_t{2}});
    CHECK(std::string(devices().resolve(candidate.state.project->tracks.back().instrument)->id) == "kj.reference-sine");
    REQUIRE(candidate.state.project->sources.size() == 1);
    const std::array<Command, 2> invalid{AssignInstrument{{3}, "kj.poly-synth"},
                                         SetDeviceParameter{{3}, "release", std::int32_t{2001}}};
    CHECK_THROWS_AS(session.commit(0, invalid), Error);
    CHECK(session.snapshot().revision == 0);
    const auto committed = session.commit(0, commands);
    std::stringstream storage;
    write_project(storage, *committed.state.project);
    CHECK(read_project(storage) == *candidate.state.project);
    CHECK(*session.undo(1).project == test_project());
    CHECK(*session.redo(2).project == *candidate.state.project);
}

TEST_CASE("Native oscillators and envelopes reconstruct a voice at any frame", "[audio]") {
    using namespace kj;
    std::int32_t shape = 0;
    const auto prepare = [&](unsigned velocity) {
        const auto instrument = poly(shape, 1000, 10, 10, 500, 100);
        return devices().find(instrument.type)->prepare(instrument, 44'000).note({44'000, 69, velocity, 4400});
    };
    const auto sine = prepare(127);
    CHECK(sample_at(sine, 25) == Catch::Approx(25.0 / 440));
    CHECK(sample_at(sine, 525) == Catch::Approx(1.0 - 0.5 * 85 / 440));
    CHECK(sample_at(sine, 1025) == Catch::Approx(0.5));
    CHECK(sample_at(sine, 1075) == Catch::Approx(-0.5));
    CHECK(sample_at(prepare(64), 1025) == Catch::Approx(0.5 * 64 / 127));
    CHECK(sine.frames == 8800);
    CHECK(sample_at(sine, 4425) == Catch::Approx(0.5 * 4375 / 4400));
    shape = 3;
    const auto square = prepare(127);
    CHECK(sample_at(square, 1010) == Catch::Approx(0.5));
    CHECK(sample_at(square, 1010) != sample_at(sine, 1010));
    shape = 2;
    CHECK(sample_at(prepare(127), 1010) == Catch::Approx(-0.4));
    shape = 1;
    CHECK(sample_at(prepare(127), 1010) == Catch::Approx(0.3));
}

TEST_CASE("Production render keeps separate overlapping occurrences and release tails", "[audio]") {
    using namespace kj;
    auto project = test_project();
    project.tracks.front().instrument = poly();
    const auto plan = prepare_playback(project, 48'000, devices());
    REQUIRE(plan.voices.size() == 2);
    CHECK(plan.voices.front().end == 24'000);
    CHECK(plan.frames == 31'680);
    const auto full = render_production_signal(project, {}, devices());
    REQUIRE(full.audio.frame_count() == plan.frames);
    REQUIRE(full.audio.channels() == 2);
    CHECK(std::ranges::any_of(std::span(full.audio.stereo).subspan(48'000), [](auto sample) { return sample != 0; }));
    const auto excerpt = render_production_signal(project, {48'000, TickRange{{480}, {960}}}, devices());
    CHECK(std::ranges::equal(excerpt.audio.stereo, std::span(full.audio.stereo).subspan(24'000, 24'000)));
}

TEST_CASE("Serial mix applies track and master controls before the stereo clamp", "[audio][contract]") {
    using namespace kj;
    auto project = test_project();
    const auto sine = poly(0, 1000, 0, 0, 1000, 0);
    project.tracks[0].instrument = project.tracks[1].instrument = sine;
    const auto plan = prepare_playback(project, 44'000, devices());
    MixScratch scratch;
    const auto sample = [&] {
        std::array<float, 1> l{}, r{};
        mix_stereo(plan, prepare_mix(project, plan, true), 25, l, r, scratch);
        return StereoLevel{l[0], r[0]};
    };
    CHECK(sample().left == Catch::Approx(std::numbers::sqrt2));
    CHECK(sample().right == Catch::Approx(std::numbers::sqrt2));
    project.tracks[0].mix = {-600, -1000, false, false};
    project.tracks[1].mix = {600, 1000, false, false};
    project.master_gain = -300;
    CHECK(sample().left == Catch::Approx(std::pow(10.0, -9.0 / 20)));
    CHECK(sample().right == Catch::Approx(std::pow(10.0, 3.0 / 20)));
    const auto clipped = render_production_signal(project, {44'000, {}}, devices());
    CHECK(clipped.left_over_range == 0);
    CHECK(clipped.right_over_range > 0);
    CHECK(analyze_signal(clipped.audio, {}, {}, 1).saturation_samples >= clipped.right_over_range);
    project.tracks[0].mix.pan = -250;
    project.tracks[1].mix.gain = silent_gain;
    CHECK(sample().left == Catch::Approx(std::pow(10.0, -9.0 / 20) * std::cos(3 * std::numbers::pi / 16)));
    CHECK(sample().right == Catch::Approx(std::pow(10.0, -9.0 / 20) * std::sin(3 * std::numbers::pi / 16)));
    project.tracks[1].mix = {0, 1000, false, true};
    CHECK(sample().left == 0.0f);
    CHECK(sample().right == Catch::Approx(std::pow(10.0, -3.0 / 20)));
    project.tracks[0].mix.solo = true;
    project.tracks[1].mix.mute = true;
    CHECK(sample().left > sample().right);
    project.tracks[0].mix.solo = false;
    CHECK(sample().left == 0.0f);
    CHECK(sample().right == 0.0f);
    project.tracks[1].mix.solo = false;
    CHECK(sample().left > 0.0f);
    project.master_gain = silent_gain;
    CHECK(sample().left == 0.0f);
    CHECK(sample().right == 0.0f);
}

TEST_CASE("Mix gestures preserve both channels until their ramp reaches its target", "[audio]") {
    using namespace kj;
    auto project = test_project();
    project.tracks[1].mix.mute = true;
    const auto plan = prepare_playback(project, 48'000, devices());
    project.tracks[0].mix.pan = 1000;
    const auto target = prepare_mix(project, plan, true);
    const std::array<StereoLevel, 2> from{{{0.5f, 0.0f}, {0, 0}}};
    MixScratch scratch;
    std::array<float, playback_block> l{}, r{};
    mix_stereo(plan, target, 1000, l, r, scratch, {}, {from, 0.5f, 0, 240});
    const auto& voice = plan.voices.front();
    CHECK(l[0] == Catch::Approx(0.25f * sample_at(voice.note, 1000)));
    CHECK(r[0] == 0.0f);
    CHECK(l[240] == 0.0f);
    CHECK(r[240] == Catch::Approx(sample_at(voice.note, 1240)));
}

TEST_CASE("First pan edit on a legacy project ramps from its historical live level", "[audio]") {
    using namespace kj;
    auto project = test_project();
    const auto plan = prepare_playback(project, 48'000, devices());
    const auto before = prepare_mix(project, plan, false);
    project.tracks[0].mix.pan = -1000;
    project.tracks[1].mix.mute = true;
    const auto after = prepare_mix(project, plan, false);
    MixScratch scratch;
    std::array<float, playback_block> l{}, r{};
    std::array<float, 1> legacy{};
    process_playback(plan, 1000, legacy);
    mix_stereo(plan, after, 1000, l, r, scratch, {}, {before.tracks, before.master, 0, 240});
    CHECK(l[0] == Catch::Approx(legacy[0]));
    CHECK(r[0] == Catch::Approx(legacy[0]));
    CHECK(r[240] == 0.0f);
    CHECK(l[240] == Catch::Approx(sample_at(plan.voices.front().note, 1240)));
}

TEST_CASE("Production state is validated and its candidate renders equal the committed PCM", "[audio][persistence][contract]") {
    using namespace kj;
    Session session(test_project(), devices());
    const std::array<Command, 3> good{AssignInstrument{{1}, "kj.poly-synth"},
        SetTrackPan{{1}, -900}, SetMasterGain{-530}};
    const std::array<Command, 2> invalid{SetTrackPan{{1}, -1001}, SetTrackGain{{3}, 1201}};
    CHECK_THROWS_AS(session.commit(0, invalid), Error);
    CHECK(session.snapshot().revision == 0);
    const auto candidate = session.preview(0, good);
    const auto committed = session.commit(0, good);
    CHECK(render_production_signal(*candidate.state.project, {}, devices()).audio.stereo ==
          render_production_signal(*committed.state.project, {}, devices()).audio.stereo);
    for (const auto* record : {"track 1 \"T\" 0 0 0 0 2", "track 1 \"T\" 0 0 0 0 1 4 180 8 120 650 160",
                               "track 1 \"T\" 1201 0 0 0 0", "track 1 \"T\" 0 -1001 0 0 0",
                               "track 1 \"T\" 0 0 0 2 0"}) {
        std::istringstream file(std::string("KJ-PROJECT 4\nproject \"x\" 2 1 3 0\ntempo 1 0 120000\nmeter 2 0 4 4\n") +
            record + "\nend\n");
        CHECK_THROWS_AS(read_project(file), Error);
    }
    std::istringstream invalid_master("KJ-PROJECT 4\nproject \"x\" 1 1 3 -6002\ntempo 1 0 120000\nmeter 2 0 4 4\nend\n");
    CHECK_THROWS_AS(read_project(invalid_master), Error);
}

TEST_CASE("Polyphony counts independent occurrences through release", "[audio]") {
    using namespace kj;
    auto project = test_project();
    project.tracks.resize(1);
    auto& track = project.tracks.front();
    track.instrument = poly();
    const auto& original = project.sources.front().notes.front().data;
    auto retrigger = original;
    retrigger.start = {960};
    retrigger.duration = {960};
    auto& source = project.sources.front();
    source.length = track.clips.front().length = {1920};
    for (int i = 0; i < 63; ++i) source.notes.push_back({{project.next_id++}, {{}, {960}, 69, 127}});
    const auto full = prepare_playback(project, 48'000, devices());
    REQUIRE(full.voices.size() == 64);
    CHECK(full.frames == 48'000);
    source.notes.push_back({{project.next_id++}, retrigger});
    CHECK_THROWS_AS(prepare_playback(project, 48'000, devices()), Error);
    track.instrument = poly(1, 180, 8, 120, 650, 0);
    CHECK(prepare_playback(project, 48'000, devices()).voices.size() == 65);
}
