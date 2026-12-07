#include "../test_devices.hpp"
#include <catch2/catch_test_macros.hpp>
#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <algorithm>
#include <limits>
#include <sstream>

using namespace kj;

TEST_CASE("Timing operations share atomic validation, stable identity and history", "[contract][unit]") {
    Session session(Project{"Timeline", 120'000, 1, {}});
    std::istringstream batch(
        "KJ-EDIT 1\ntempo.add-point 3840 140125\nmeter.add-point 3840 3 4\n"
        "meter.add-point 6720 6 8\ntempo.add-point 240 107003\n");
    const auto commands = read_batch(batch);
    const auto preview = session.preview(0, commands);
    REQUIRE(preview.created_timing == std::vector<std::uint64_t>{3, 4, 5, 6});
    CHECK(session.snapshot().project->tempos.size() == 1);
    const auto added = session.commit(0, commands);
    REQUIRE(*added.state.project == *preview.state.project);
    CHECK(added.state.project->tempos[1].id == TempoPointId{6});
    const auto reject = [&](Command command) {
        CHECK_THROWS_AS(session.commit(1, std::span{&command, 1}), Error);
        CHECK(session.snapshot().project == added.state.project);
    };
    reject(SetTempo{121'000});
    reject(MoveTempoPoint{{1}, {120}});
    reject(RemoveMeterPoint{{2}});
    reject(AddTempoPoint{{240}, 150'000});
    reject(AddMeterPoint{{4000}, {3, 4}});
    reject(EditMeterPoint{{4}, {5, 4}});
    reject(MoveMeterPoint{{4}, {7680}});
    reject(RemoveMeterPoint{{4}});
    reject(EditMeterPoint{{5}, {5, 7}});
    const Command changes[]{EditTempoPoint{{1}, 125'000}, MoveTempoPoint{{3}, {4200}},
        RemoveTempoPoint{{6}}, EditMeterPoint{{5}, {12, 8}}, RemoveMeterPoint{{4}}, MoveMeterPoint{{5}, {7680}}};
    const auto edited = session.commit(1, changes);
    CHECK(edited.state.project->tempos[1] == TempoPoint{{3}, {4200}, 140'125});
    CHECK(edited.state.project->meters[1] == MeterPoint{{5}, {7680}, {12, 8}});
    CHECK(*session.undo(2).project == *added.state.project);
    CHECK(*session.redo(3).project == *edited.state.project);
    std::ostringstream saved;
    write_project(saved, *session.snapshot().project);
    std::istringstream reopened(saved.str());
    CHECK(read_project(reopened) == *edited.state.project);
    session.undo(4);
    const auto blank = session.undo(5);
    const Command after_undo[]{AddTempoPoint{{480}, 125'000}};
    CHECK(session.commit(blank.revision, after_undo).created_timing == std::vector<std::uint64_t>{7});
}

TEST_CASE("Meter boundaries, source subdivisions and position round trips are exact", "[unit]") {
    const MeterPoint points[]{{{2}, {}, {4, 4}}, {{3}, {3840}, {3, 4}}, {{4}, {6720}, {6, 8}},
                              {{5}, {12480}, {4, 4}}};
    const MeterIndex meter(points);
    const auto waltz = meter.position({4800});
    const auto compound = meter.position({7200});
    CHECK(waltz.bar == 2);
    CHECK(waltz.beat == 2);
    CHECK(waltz.meter.beat_ticks() == 960);
    CHECK(compound.bar == 3);
    CHECK(compound.beat == 2);
    CHECK(compound.meter.beat_ticks() == 480);
    CHECK(meter.position({12480}).bar == 5);
    CHECK(meter.previous_bar({6720}) == Tick{3840});
    CHECK(meter.next_bar({6720}) == Tick{9600});
    CHECK(meter.snap_bar({8160}) == Tick{9600});
    CHECK(meter.snap_bar({8159}) == Tick{6720});
    CHECK(meter.snap_bar({max_tick}) <= Tick{max_tick});
    for (const Tick tick : {Tick{}, Tick{3990}, Tick{7441}, Tick{12480}, Tick{max_tick}}) {
        const auto location = meter.position(tick);
        CHECK(meter.tick(location.bar, location.beat, location.beat_tick) == tick);
    }
    CHECK_THROWS_AS(meter.tick(2, 4, 0), Error);
    CHECK(snap_to(250, ticks_per_quarter / 4) == 240);
    CHECK(snap_to(250, ticks_per_quarter / 6) == 320);
    CHECK(snap_to(250, 0) == 250);
}

TEST_CASE("Format 3 rejects invalid and incomplete maps", "[persistence]") {
    for (const auto* content : {
        "end\n", "tempo 1 0 120000\nend\n", "meter 2 0 4 4\nend\n",
        "tempo 1 1 120000\nmeter 2 0 4 4\nend\n", "tempo 1 0 120000\nmeter 2 0 6 7\nend\n",
        "tempo 1 0 120000\ntempo 3 0 140000\nmeter 2 0 4 4\nend\n",
        "tempo 1 0 120000\nmeter 2 0 4 4\nmeter 3 3600 3 4\nend\n",
        "tempo 1 0 120000\nmeter 1 0 4 4\nend\n", "tempo 1 0 120000\nmeter 2 0 6\n",
        "tempo 1 0 120000\nmeter 2 0 6 8\n"
    }) {
        CAPTURE(content);
        std::istringstream input(std::string("KJ-PROJECT 3\nproject \"x\" 1 1 4\n") + content);
        CHECK_THROWS_AS(read_project(input), Error);
    }
}

TEST_CASE("Playback and reference excerpts align across a tempo boundary", "[audio]") {
    Project project{"Crossing", 120'000, 6, {{{1}, "Piano", {
        {{2}, "One", {}, {1920}, {1}}, {{3}, "Two", {1920}, {1920}, {1}}
    }}}, {{{1}, "Linked", {1920}, {{{4}, {{480}, {960}, 69, 100}},
                                  {{5}, {{960}, {480}, 72, 81}}}}}, 2};
    project.tempos.push_back({{3}, {960}, 60'000});
    project.next_timing_id = 4;
    const auto live = prepare_playback(project, 48'000, kj::test::devices());
    REQUIRE(live.voices.size() == 4);
    CHECK(live.voices[0].begin == 12'000);
    CHECK(live.voices[0].end == 48'000);
    CHECK(live.voices[1].begin == 24'000);
    CHECK(live.voices[2].begin == 96'000);
    CHECK(playback_tick(live, 24'000) == Tick{960});
    CHECK(playback_tick(live, 36'000) == Tick{1200});
    CHECK(playback_tick(live, live.frames) == Tick{3840});
    const auto full = render_signal(project, {}, kj::test::devices());
    REQUIRE(full.audio.mono.size() == live.frames);
    const auto excerpt = render_signal(project, {48'000, TickRange{{720}, {1200}}}, kj::test::devices());
    CHECK(excerpt.start_frame == 18'000);
    REQUIRE(excerpt.audio.mono.size() == 18'000);
    CHECK(std::ranges::equal(excerpt.audio.mono, std::span(full.audio.mono).subspan(18'000, 18'000)));
    project.meters.push_back({{4}, {3840}, {6, 8}});
    project.next_timing_id = 5;
    CHECK(render_reference(project, kj::test::devices()).mono == full.audio.mono);
}

TEST_CASE("Sample inverse selects the greatest tick at a shared quantized frame", "[unit]") {
    const TempoPoint points[]{{{1}, {}, 999'000}, {{3}, {1}, 888'000}, {{4}, {2}, 999'000}};
    const TempoIndex timing(points, 8000);
    CHECK(timing.frame({1}) == SampleFrame{0});
    CHECK(timing.tick({0}) == Tick{1});
    CHECK(timing.tick({std::numeric_limits<std::uint64_t>::max()}) == Tick{max_tick});
    CHECK_THROWS_AS(TempoIndex(points, 192'001), Error);
}
