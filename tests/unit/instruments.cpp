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

TEST_CASE("Audio-only tracks have no instrument and stay silent for MIDI", "[unit][contract][persistence][audio]") {
    using namespace kj;
    Session session(test_project(), devices());
    std::istringstream edit("KJ-EDIT 1\ndevices.remove-instrument 1\ndevices.remove-instrument 3\n");
    const auto commands = read_batch(edit);
    REQUIRE(commands.size() == 2);
    const auto committed = session.commit(0, commands);
    const auto& project = *committed.state.project;
    for (const auto& track : project.tracks) {
        CHECK(audio_only(track.instrument));
        CHECK(devices().resolve(track.instrument) == nullptr);
        CHECK(device_label(devices(), track.instrument) == "Audio only");
    }
    // An empty type still selects the default instrument; the reserved type does not.
    CHECK(device_label(devices(), DeviceState{}) != "Audio only");

    std::stringstream storage;
    write_project(storage, project);
    CHECK(read_project(storage) == project);

    const auto silent = render_production_signal(project, {}, devices()).audio.stereo;
    CHECK(!silent.empty());
    CHECK(std::ranges::all_of(silent, [](std::int16_t sample) { return sample == 0; }));
    const auto sounding = render_production_signal(*session.undo(committed.state.revision).project, {}, devices());
    CHECK(std::ranges::any_of(sounding.audio.stereo, [](std::int16_t sample) { return sample != 0; }));

    const std::array<Command, 1> restore{AssignInstrument{{1}, "kj.poly-synth"}};
    const auto restored = session.commit(session.snapshot().revision, std::array<Command, 1>{RemoveInstrument{{1}}});
    const auto again = session.commit(restored.state.revision, restore);
    CHECK(std::string(devices().resolve(again.state.project->tracks.front().instrument)->id) == "kj.poly-synth");
    CHECK_THROWS_AS(session.preview(again.state.revision, std::array<Command, 1>{RemoveInstrument{{99}}}), Error);
    const std::array<Command, 2> edit_missing{RemoveInstrument{{1}}, SetDeviceParameter{{1}, "level", std::int32_t{10}}};
    CHECK_THROWS_AS(session.preview(again.state.revision, edit_missing), Error);

    std::ostringstream routing, older;
    write_discovery(routing, devices(), Discovery::routing);
    write_discovery(older, devices(), Discovery::patterns);
    CHECK(routing.str().find("devices.remove-instrument") != std::string::npos);
    CHECK(older.str().find("devices.remove-instrument") == std::string::npos);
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

TEST_CASE("Drive descriptor clips stereo independently and preserves silence", "[unit][audio]") {
    const auto* provider = devices().effect("kj.drive");
    REQUIRE(provider);
    const auto kernel = provider->prepare(600);
    std::array<float, 3> left{0.8f, -0.25f, 0}, right{-0.9f, 0.1f, 0};
    kernel.process(kernel.coefficient, left, right);
    CHECK(left[0] == 1.0f);
    CHECK(right[0] == -1.0f);
    CHECK(left[1] == Catch::Approx(-0.49881558));
    CHECK(right[1] == Catch::Approx(0.19952623));
    CHECK(left[2] == 0.0f);
    CHECK(right[2] == 0.0f);
}

TEST_CASE("Shared stereo bus, ordered clipping and post-pan send", "[audio][contract][persistence]") {
    using namespace kj;
    Session session(test_project(), devices());
    std::istringstream edit("KJ-EDIT 1\ngroups.add \"Sum\"\nrouting.output 1 6\nrouting.output 3 6\n"
        "tracks.set-pan 1 -1000\ntracks.set-gain 1 1200\ntracks.set-pan 3 1000\ninserts.add 6 \"kj.drive\" 2400\n"
        "inserts.add 6 \"kj.drive\" -1200\ngroups.set-gain 6 -600\nrouting.send 1 6 -600\n");
    const auto commands = read_batch(edit);
    const auto preview = session.preview(0, commands);
    CHECK(session.snapshot().project->groups.empty());
    const auto project = session.commit(0, commands).state.project;
    REQUIRE(*preview.state.project == *project);
    const auto plan = prepare_playback(*project, 48000, devices());
    auto scratch = std::make_unique<MixScratch>();
    const auto sample = [&](const Project& value) {
        std::array<float, 1> l{}, r{};
        std::array<StereoLevel, 3> peaks{};
        mix_stereo(plan, prepare_mix(value, plan, true), 25, l, r, *scratch, peaks);
        if (!value.groups.empty() && value.tracks[0].output.value) CHECK(peaks.back().left == std::abs(l.front()));
        return StereoLevel{l.front(), r.front()};
    };
    auto reference = *project;
    reference.tracks[0].output = reference.tracks[1].output = {};
    reference.tracks[0].sends.clear();
    reference.groups.clear();
    const auto dry = sample(reference);
    REQUIRE(std::abs(dry.left) > 0.001f);
    const auto wet = sample(*project);
    const auto expected = [](float signal) {
        return std::clamp(signal * 15.8489319f, -1.0f, 1.0f) * 0.25118864f * 0.50118723f;
    };
    CHECK(wet.left == Catch::Approx(expected(dry.left * 1.50118723f)));
    CHECK(wet.right == Catch::Approx(expected(dry.right)));
    auto changed = *project;
    changed.tracks[0].mix.mute = true;
    CHECK(sample(changed).left == 0.0f);
    changed.tracks[0].mix.mute = false;
    changed.tracks[0].mix.solo = true;
    CHECK(sample(changed).right == 0.0f);
    changed = *project;
    changed.groups.front().inserts[0].bypass = true;
    CHECK(sample(changed).right == Catch::Approx(dry.right * 0.25118864f * 0.50118723f));
    changed.tracks[0].output = {};
    CHECK(sample(changed).left == Catch::Approx(dry.left * (1 + 0.50118723f * 0.25118864f * 0.50118723f)));
    const auto moved = session.commit(1, std::array<Command, 1>{MoveInsert{6, {8}, 0}}).state;
    CHECK(sample(*moved.project).left != wet.left);
    CHECK(sample(*moved.project).left == Catch::Approx(
        std::clamp(dry.left * 1.50118723f * 0.25118864f * 15.8489319f, -1.0f, 1.0f) * 0.50118723f));
    CHECK(*session.undo(2).project == *project);
    CHECK(*session.redo(3).project == *moved.project);
    CHECK_THROWS_AS(session.commit(4, std::array<Command, 1>{RemoveGroup{{6}}}), Error);
    CHECK_THROWS_AS(session.commit(4, std::array<Command, 1>{SetOutput{{1}, {1}}}), Error);
    CHECK_THROWS_AS(session.commit(4, std::array<Command, 1>{SetSend{{3}, {99}, 0}}), Error);
    CHECK_THROWS_AS(session.commit(4, std::array<Command, 1>{SetOutput{{6}, {6}}}), Error);
    CHECK_THROWS_AS(session.commit(1, commands), Error);
    CHECK_THROWS_AS(session.commit(4, std::vector<Command>(9, AddInsert{1, "kj.drive", 0})), Error);
    CHECK(session.snapshot().revision == 4);
    changed = *project;
    changed.groups[0].inserts[0].type = "missing.effect";
    std::stringstream storage;
    write_project(storage, changed);
    CHECK(read_project(storage) == changed);
    CHECK(sample(changed).right == Catch::Approx(dry.right * 0.25118864f * 0.50118723f));
}

TEST_CASE("Invalid kernel fails before a routing transaction publishes", "[contract][audio]") {
    using namespace kj;
    auto catalog = DeviceCatalog(devices());
    static const EffectProvider faulty{"test.fault", "Fault", "Value", 0, 1, 0,
        [](int) noexcept { return StereoKernel{1, nullptr}; }};
    catalog.register_effect(faulty);
    Session session(test_project(), catalog);
    const auto prior = session.snapshot();
    auto invalid = test_project();
    invalid.tracks[0].inserts.push_back({{invalid.next_id++}, "test.fault", 0});
    CHECK_THROWS_AS(Session(invalid, catalog), Error);
    const std::array<Command, 2> edit{SetTrackGain{{1}, -900}, AddInsert{1, "test.fault", 0}};
    CHECK_THROWS_AS(session.preview(0, edit), Error);
    CHECK_THROWS_AS(session.commit(0, edit), Error);
    CHECK(session.snapshot().project == prior.project);
    CHECK(session.snapshot().revision == prior.revision);
}

TEST_CASE("Routed live blocks agree with offline PCM through a parallel return", "[audio]") {
    using namespace kj;
    auto project = test_project();
    project.groups.push_back({{project.next_id++}, "Bus", -500, {{{project.next_id++}, "kj.drive", 1200}}});
    project.tracks.front().sends.push_back({{project.next_id++}, project.groups.front().id, -600});
    project.tracks.back().output = project.groups.front().id;
    project.tracks.back().inserts.push_back({{project.next_id++}, "kj.drive", -300});
    project.tracks.front().mix.pan = -300;
    const auto plan = prepare_playback(project, 48000, devices());
    const auto mix = prepare_mix(project, plan, true);
    const auto pcm = render_production_signal(project, {}, devices()).audio;
    REQUIRE(pcm.frame_count() == plan.frames);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 113> left{}, right{};
    const auto quantize = [](float sample) { return std::lround(32767 * std::clamp(sample, -1.0f, 1.0f)); };
    for (std::size_t i = 0; i < plan.frames; i += left.size()) {
        mix_stereo(plan, mix, i, left, right, *scratch);
        for (std::size_t j = 0; j < left.size() && i + j < plan.frames; ++j) {
            if (quantize(left[j]) != pcm.stereo[2*(i+j)] || quantize(right[j]) != pcm.stereo[2*(i+j)+1])
                FAIL("Stereo mismatch at " << i+j);
        }
    }
}
