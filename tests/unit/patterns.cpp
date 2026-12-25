#include "../test_devices.hpp"
#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <sstream>

namespace {

using namespace kj;

EditResult commit(Session& session, std::initializer_list<Command> operations) {
    return session.commit(session.snapshot().revision, operations);
}

TEST_CASE("Pattern variation clones each shared MIDI source once and keeps track ownership", "[unit][contract][persistence]") {
    Session session(Project{"Patterns", 120'000, 1, {}}, kj::test::devices());
    const auto added = commit(session, {AddTrack{"Low"}, AddTrack{"High"}, AddPattern{"Main", {3840}}});
    const PatternId pattern{added.created.at(2)};
    const TrackId low{added.created.at(0)}, high{added.created.at(1)};
    const auto first = commit(session, {AddPatternLane{pattern, low, "Pulse"}});
    const auto source = first.created_sources.front();
    const PatternLaneId first_lane{first.created.front()};
    const auto second = commit(session, {AddPatternLane{pattern, high, "Accent", source},
        AddSourceNote{source, {{7}, {120}, 59, 103}}, PlacePattern{pattern, {}}});
    const PatternLaneId second_lane{second.created.at(0)};
    const PatternPlacementId placement{second.created.at(2)};
    REQUIRE(second.state.project->patterns.front().lanes[1].source == source);
    CHECK_THROWS_AS(commit(session, {RemoveTrack{low}}), Error);
    CHECK_THROWS_AS(commit(session, {RemoveSource{source}}), Error);
    CHECK_THROWS_AS(commit(session, {RemovePattern{pattern}}), Error);
    CHECK_THROWS_AS(commit(session, {ResizePattern{pattern, {126}}}), Error);
    CHECK_THROWS_AS(commit(session, {ResizeSource{source, {3900}}}), Error);
    CHECK(session.snapshot().project == second.state.project);
    const auto reordered = commit(session, {ReorderPatternLane{pattern, second_lane, 0}});
    CHECK(reordered.state.project->patterns.front().lanes.front().track == high);
    CHECK(reordered.state.project->patterns.front().lanes.back().id == first_lane);

    std::vector<Command> repeats;
    for (int i = 1; i < 8; ++i) repeats.emplace_back(DuplicatePatternPlacement{placement, {3840 * i}, false});
    const auto linked = session.commit(reordered.state.revision, repeats);
    REQUIRE(linked.state.project->pattern_placements.size() == 8);
    const auto last = linked.state.project->pattern_placements.back();
    const Command unique = MakePatternUnique{last.id};
    const auto preview = session.preview(linked.state.revision, std::span{&unique, 1});
    REQUIRE(preview.created_sources.size() == 1);
    CHECK_THROWS_AS(session.preview(linked.state.revision, std::span{&unique, 1}, 2), Error);
    CHECK(session.snapshot().project == linked.state.project);
    const auto final = commit(session, {unique});
    REQUIRE(*final.state.project == *preview.state.project);
    const auto& original = final.state.project->patterns.front();
    const auto& variation = final.state.project->patterns.back();
    CHECK(original.lanes.front().id != variation.lanes.front().id);
    CHECK(variation.lanes.front().track == original.lanes.front().track);
    CHECK(variation.lanes.front().source == variation.lanes.back().source);
    CHECK(variation.lanes.front().source != source);
    CHECK(final.state.project->pattern_placements.front().pattern == original.id);
    CHECK(final.state.project->pattern_placements.back() == PatternPlacement{last.id, variation.id, last.start});
    CHECK(find_source(*final.state.project, variation.lanes.front().source)->notes.front().id !=
          find_source(*final.state.project, source)->notes.front().id);
    CHECK(final.state.project->tracks == linked.state.project->tracks);
    const auto undone = session.undo(final.state.revision);
    CHECK(undone.project->patterns.size() == 1);
    CHECK(undone.project->next_id == final.state.project->next_id);
    CHECK(undone.project->next_source_id == final.state.project->next_source_id);
    CHECK_THROWS_AS(session.commit(final.state.revision, std::span{&unique, 1}), Error);
    const auto redone = session.redo(undone.revision);
    CHECK(*redone.project == *final.state.project);

    std::stringstream storage;
    write_project(storage, *redone.project);
    unsigned format{};
    CHECK(read_project(storage, &format) == *redone.project);
    CHECK(format == project_format_version);
    auto invalid = *redone.project;
    invalid.patterns.back().lanes.front().id = second_lane;
    CHECK_THROWS_AS(validate(invalid), Error);
    invalid = *redone.project;
    invalid.patterns.back().lanes.front().source = {1000};
    CHECK_THROWS_AS(validate(invalid), Error);
    invalid = *redone.project;
    invalid.pattern_placements.back().pattern = {1000};
    CHECK_THROWS_AS(validate(invalid), Error);
    const auto removed = commit(session, {RemovePatternLane{pattern, first_lane}, RemoveTrack{low},
        BindPatternLane{variation.id, variation.lanes.back().id, high}});
    CHECK(find_source(*removed.state.project, source) != nullptr);
}

TEST_CASE("Mixed arrangement and preview route pattern voices at exact tempo endpoints", "[audio]") {
    Session session(Project{"Schedules", 120'000, 1, {}}, kj::test::devices());
    commit(session, {AddTrack{"Left"}, AddTrack{"Right"}, AddPattern{"Pulse", {960}}});
    commit(session, {AddPatternLane{{3}, {1}, "Left"}, AddPatternLane{{3}, {2}, "Right"},
        AddTempoPoint{{1200}, 90'000}, SetTrackPan{{1}, -1000}, SetTrackPan{{2}, 1000}});
    const auto result = commit(session, {
        AddSourceNote{{1}, {{120}, {360}, 60, 110}}, AddSourceNote{{2}, {{240}, {40}, 69, 83}},
        PlacePattern{{3}, {960}}, PlacePattern{{3}, {1440}}, PlaceSource{{2}, {2}, "Ordinary clip", {}}});
    const auto& project = *result.state.project;
    constexpr unsigned rate = 48'000;
    const auto plan = prepare_playback(project, rate, kj::test::devices());
    REQUIRE(plan.voices.size() == 5);
    CHECK(plan.length == Tick{2400});
    CHECK(plan.tracks == std::vector<TrackId>{{1}, {2}});
    CHECK(plan.voices[0].channel == 1);
    CHECK(plan.voices[1].channel == 0);
    CHECK(plan.voices[1].begin == plan.timing.frame({1080}).value);
    CHECK(plan.voices[1].end == plan.timing.frame({1440}).value);
    const auto preview = prepare_pattern_playback(project, {3}, pattern_loop_tempo(project, {3}, {}), rate, kj::test::devices());
    REQUIRE(preview.voices.size() == 2);
    CHECK(preview.length == Tick{960});
    CHECK(preview.voices.front().begin == 3000);
    const auto mix = render_signal(project, {rate, {}, true}, kj::test::devices());
    CHECK(mix.audio.channels() == 2);
    CHECK(mix.scheduled_note_frames > 0);

    auto excessive = project;
    excessive.sources.front().notes.clear();
    for (unsigned i = 0; i < 1024; ++i)
        excessive.sources.front().notes.push_back({{excessive.next_id++}, {{0}, {1}, 60, 100}});
    for (unsigned i = 0; i < 256; ++i)
        excessive.pattern_placements.push_back({{excessive.next_id++}, {3}, {0}});
    CHECK_THROWS_MATCHES(prepare_playback(excessive, rate, empty_device_catalog), Error,
                         Catch::Matchers::Message("Expanded MIDI occurrences exceed the scheduling limit"));
}

TEST_CASE("A pattern loops at the tempo and meter of the place where it is used", "[audio][unit]") {
    // 70 BPM in 4/4, 140 BPM in 3/4 from bar 41.
    constexpr std::int64_t bar = 3840, late = 40 * bar;
    Session session(Project{"Loop tempo", 70'000, 1, {}}, kj::test::devices());
    const auto made = commit(session, {AddTrack{"Lead"}, AddPattern{"Main", {bar}}, AddPattern{"Unplaced", {bar}},
        AddTempoPoint{{late}, 140'000}, AddMeterPoint{{late}, {3, 4}}});
    const PatternId main{made.created.at(1)}, unplaced{made.created.at(2)};
    const auto lane = commit(session, {AddPatternLane{main, {made.created.at(0)}, "Lead"}, PlacePattern{main, {late}}});
    const auto placed = commit(session, {AddSourceNote{lane.created_sources.front(), {{960}, {240}, 60, 100}}});
    auto project = *placed.state.project;

    CHECK(pattern_loop_tempo(project, main, {}) == LoopTempo{140'000, {3, 4}, LoopTempoSource::placement});
    CHECK(pattern_loop_tempo(project, unplaced, {late}) == LoopTempo{70'000, {4, 4}, LoopTempoSource::initial});
    CHECK(pattern_loop_tempo(project, main, {}, 90'000) == LoopTempo{90'000, {3, 4}, LoopTempoSource::chosen});

    // Used in both parts, it follows the playhead. The end of a placement is outside it.
    project.pattern_placements.push_back({{project.next_id++}, main, {bar}});
    CHECK(pattern_loop_tempo(project, main, {late + 10}) == LoopTempo{140'000, {3, 4}, LoopTempoSource::playhead});
    CHECK(pattern_loop_tempo(project, main, {bar}) == LoopTempo{70'000, {4, 4}, LoopTempoSource::playhead});
    CHECK(pattern_loop_tempo(project, main, {late + bar}).source == LoopTempoSource::placement);
    CHECK(pattern_loop_tempo(project, main, {late + bar}).milli_bpm == 70'000);

    // A tempo change under the placement counts at the playhead. A ramp is held at the start of the placement.
    auto moving = project;
    moving.tempos.push_back({{moving.next_timing_id++}, {late + bar / 2}, 200'000});
    CHECK(pattern_loop_tempo(moving, main, {late + bar / 2}).milli_bpm == 200'000);
    moving.tempos[1].ramp = true;
    CHECK(pattern_loop_tempo(moving, main, {late + bar / 4}).milli_bpm == 140'000);
    moving.tempos.pop_back();
    moving.tempos[0].ramp = true;
    CHECK(pattern_loop_tempo(moving, main, {2 * bar - 1}).milli_bpm == tempo_at(moving.tempos, {bar}));

    // The loop is as long as one bar of quarters at its tempo, and synchronized devices see that tempo and meter.
    const auto plan = prepare_pattern_playback(project, main, pattern_loop_tempo(project, main, {late}), 48'000, kj::test::devices());
    CHECK(plan.timing.frame(plan.length).value == 4 * 48'000 * 60 / 140);
    REQUIRE(plan.voices.size() == 1);
    CHECK(plan.voices.front().begin == 48'000 * 60 / 140);
    REQUIRE(plan.boundaries.size() == 1);
    CHECK((plan.boundaries.front().frame == 0 && plan.boundaries.front().tempo == 140'000 && plan.boundaries.front().meter == Meter{3, 4}));
}

} // namespace
