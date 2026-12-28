#include <kj/composition.hpp>
#include <kj/live_monitor.hpp>
#include <kj/midi_edit.hpp>
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace kj;

TEST_CASE("A fake port records on the compensated audio clock as one undo step", "[unit][midi-take]") {
    const auto catalog = make_application_devices();
    for (const auto rate : {44100u, 48000u}) for (const auto block : {64u, 512u}) {
        CAPTURE(rate, block);
        Session session{Project{"Take", 120000, 1, {}}, catalog};
        const auto initial = session.commit(0, std::array<Command, 1>{AddTrack{"Keys"}}).state;
        const auto track = initial.project->tracks.front().id;
        const TempoIndex timing(initial.project->tempos, rate);
        auto inputs = std::make_unique<LiveInputs>();
        MidiReceiver receiver;
        receiver.route(inputs->queues[1], {}, {}, true);
        MidiCapture capture(64);
        inputs->capture = &capture;
        LivePerformance player;
        constexpr unsigned output = 145, compensation = 256;
        const auto us = [rate](std::uint64_t frame) { return 1000000 + (frame * 1000000 + rate / 2) / rate; };
        const auto send = [&](unsigned tick, std::initializer_list<std::uint8_t> bytes) {
            REQUIRE(receiver.receive(inputs->queues[1], {bytes.begin(), bytes.size()},
                                     us(timing.frame({tick}).value + output + compensation)));
        };
        send(100, {0x90, 60, 99});
        send(154, {0x90, 63, 55});
        send(202, {0x80, 63, 0});
        send(300, {0xe0, 0, 96});
        send(350, {0xd0, 77});
        send(401, {0xb0, 1, 123});
        send(590, {0xb0, 64, 127});
        send(600, {0x90, 60, 0});
        send(781, {0xb0, 64, 0});
        for (unsigned frame = 0; frame < rate; frame += block) {
            capture.begin(us(frame), rate, output + compensation);
            player.collect(*inputs, us(frame), rate, block);
            capture.advance(block);
        }
        const auto take = finish_midi(capture, timing, {});
        REQUIRE(take.notes.size() == 2);
        CHECK(take.notes[0].velocity == 99);
        CHECK(std::abs(take.notes[0].start.value - 100) <= 1);
        CHECK(std::abs(take.notes[0].duration.value - 681) <= 1);
        CHECK(std::abs(take.notes[1].duration.value - 48) <= 1);
        REQUIRE(take.controls.size() == 4);
        CHECK(take.controls[0].points.back().value == 123);
        CHECK(take.controls[1].points.back().value == 0);
        CHECK(take.controls[2].points.back().value == 4096);
        CHECK(take.controls[3].points.back().value == 77);
        const auto edit = midi_edit(*initial.project, {track, {}}, take);
        const auto recorded = session.commit(initial.revision, edit.commands, max_bulk_notes).state;
        REQUIRE(recorded.project->sources.front().notes.size() == 2);
        CHECK(recorded.project->sources.front().controls == take.controls);
        const auto undone = session.undo(recorded.revision).project;
        CHECK(undone->tracks == initial.project->tracks);
        CHECK(undone->sources == initial.project->sources);
    }
}

TEST_CASE("A held note wraps and ends with the take. Dense control ramps reduce without error", "[unit][midi-take]") {
    const TempoPoint tempo{{1}, {}, 120000};
    const TempoIndex timing({&tempo, 1}, 48000);
    MidiCapture capture(256);
    for (unsigned i = 0; i < 120; ++i) {
        capture.begin(1000000 + i * 1000, 48000, 0);
        if (i == 90) capture.append({0, 64, 77, 1, true});
        capture.append({0, 1, i, 0, false, ProcessorEventKind::controller});
        capture.advance(25);
    }
    const auto take = finish_midi(capture, timing, {}, {100});
    REQUIRE(take.notes.size() == 2);
    CHECK(take.notes.front().duration.value == 20);
    CHECK(take.notes.back().duration.value == 10);
    REQUIRE(take.controls.size() == 1);
    CHECK(take.controls.front().points.size() == 4);
    CHECK(take.controls.front().points.front().value == 100);
}

TEST_CASE("A punch leaves both tails and its linked sibling intact. A stale take can be recovered", "[unit][midi-take]") {
    const auto catalog = make_application_devices();
    Session session{Project{"Punch", 120000, 1, {}}, catalog};
    const auto initial = session.commit(0, std::array<Command, 4>{AddTrack{"Keys"}, AddClip{{1}, "A", {}, {960}},
        AddSourceNote{{1}, {{}, {960}, 60, 90}}, DuplicateLinked{{2}, {1}, {1920}}}).state;
    const MidiPerformance take{{240}, {{{}, {240}, 62, 80}}, {}};
    const auto edit = midi_edit(*initial.project, {{1}, {240}, {}, true}, take);
    const auto result = session.commit(initial.revision, edit.commands, max_bulk_notes).state;
    REQUIRE(result.project->sources.size() == 2);
    CHECK(result.project->sources.front() == initial.project->sources.front());
    CHECK(result.project->sources.back().notes.size() == 3);
    CHECK_THROWS(session.commit(initial.revision, edit.commands));
    const auto fresh = midi_edit(*result.project, {{1}, {240}, {}, false, true}, take);
    CHECK(session.commit(result.revision, fresh.commands).state.project->sources.size() == 3);
}

TEST_CASE("Capture exhaustion retains a closed prefix and the public creation budget is respected", "[unit][midi-take]") {
    const auto catalog = make_application_devices();
    Session session{Project{"Limits", 120000, 1, {}}, catalog};
    const auto initial = session.commit(0, std::array<Command, 1>{AddTrack{"Keys"}}).state;
    MidiCapture capture(1);
    capture.begin(1000, 48000, 0);
    capture.append({0, 60, 120, 1, true});
    capture.append({0, 60, 0, 1, false});
    capture.advance(500);
    auto take = finish_midi(capture, TempoIndex(initial.project->tempos, 48000), {});
    REQUIRE(take.limited);
    REQUIRE(take.notes.size() == 1);
    CHECK(take.notes[0].duration.value == 20);
    take.notes.resize(max_bulk_notes, take.notes[0]);
    const auto edit = midi_edit(*initial.project, {{1}, {}}, take);
    CHECK(edit.skipped_notes == 2);
    CHECK(session.commit(initial.revision, edit.commands, max_bulk_notes).state.project->sources.front().notes.size() == max_bulk_notes - 2);
}

TEST_CASE("A partial first pass replaces only the played part of a pattern", "[unit][midi-take]") {
    const auto catalog = make_application_devices();
    Session session{Project{"Loop", 120000, 1, {}}, catalog};
    const auto initial = session.commit(0, std::array<Command, 4>{AddTrack{"Keys"}, AddPattern{"Loop", {960}},
        AddPatternLane{{2}, {1}, "Keys"}, AddSourceNote{{1}, {{500}, {100}, 71, 100}}}).state;
    const MidiPerformance take{{960}, {{{}, {240}, 62, 80}}, {}, false, {240}};
    const auto edit = midi_edit(*initial.project, {{1}, {}, {2}, true}, take);
    const auto preview = session.preview(initial.revision, edit.commands, max_bulk_notes).state;
    const auto recorded = session.commit(initial.revision, edit.commands, max_bulk_notes).state;
    CHECK(*preview.project == *recorded.project);
    CHECK(recorded.project->sources.front().notes.size() == 2);
}

TEST_CASE("Dense lanes split at the decoder limit and extend the same clip", "[unit][midi-take]") {
    const auto catalog = make_application_devices();
    Session session{Project{"Controls", 120000, 1, {}}, catalog};
    const auto initial = session.commit(0, std::array<Command, 2>{AddTrack{"Keys"}, AddClip{{1}, "A", {}, {960}}}).state;
    MidiPerformance take{{70000}, {}, {{1, {}}}};
    for (int i = 0; i < 70000; ++i) take.controls.front().points.push_back({{i}, i % 128});
    const auto edit = midi_edit(*initial.project, {{1}, {960}}, take);
    REQUIRE(edit.commands.size() == 3);
    const auto recorded = session.commit(initial.revision, edit.commands, max_bulk_notes).state;
    CHECK(recorded.project->tracks.front().clips.front().length.value == 70960);
    REQUIRE(recorded.project->sources.front().controls.size() == 1);
    CHECK(recorded.project->sources.front().controls.front().points.size() == 70000);
}

TEST_CASE("The last drain retains releases through Stop and excludes later attacks", "[unit][midi-take]") {
    MidiCapture capture(4);
    capture.begin(10000, 48000, 0);
    capture.append({0, 60, 110, 1, true});
    capture.advance(480);
    capture.finish(20000, 18000);
    capture.arrival(17500);
    capture.append({0, 60, 0, 1, false});
    capture.arrival(18500);
    capture.append({0, 64, 110, 2, true});
    capture.advance(0);
    REQUIRE(capture.events().size() == 2);
    CHECK(capture.events().back().frame == 360);
    CHECK(capture.end.load() == 384);
}

TEST_CASE("Recording admits an empty channel in both playback plans", "[unit][midi-take]") {
    const auto catalog = make_application_devices();
    Session session{Project{"Empty", 120000, 1, {}}, catalog};
    const auto initial = session.commit(0, std::array<Command, 2>{AddTrack{"Keys"}, AddPattern{"Loop", {960}}}).state;
    const auto& project = *initial.project;
    const auto track = project.tracks.front().id;
    const auto song = prepare_playback(project, 48000, catalog, {}, false, nullptr, {}, {}, Tick{960}, track);
    const auto pattern = prepare_pattern_playback(project, project.patterns.front().id, {120000, {}}, 48000, catalog,
                                                  {}, nullptr, {}, track);
    for (const auto* plan : {&song, &pattern}) {
        REQUIRE(plan->tracks.size() == 1);
        CHECK(plan->tracks.front() == track);
        CHECK(plan->stereo_channels.size() == 1);
        CHECK(plan->frames == 24000);
    }
    CHECK(prepare_playback(project, 48000, catalog).tracks.empty());
}

} // namespace
