#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>

#include "../providers/test_provider.hpp"
#include "core/WorkspaceState.hpp"

#include <catch2/catch_test_macros.hpp>

#include <sstream>

using namespace kj;

namespace {

std::vector<Command> batch(const std::string& records) {
    std::istringstream input("KJ-EDIT 1\n" + records);
    return read_batch(input);
}

Project edited(const Project& project, const std::string& records) {
    Session session(project);
    return *session.commit(0, batch(records)).state.project;
}

ErrorCode code_of(auto&& action) {
    try { action(); } catch (const Error& error) { return error.code; }
    FAIL("Expected an error");
    return ErrorCode::io;
}

} // namespace

TEST_CASE("Markers are edited, ordered, undone and saved as project entities", "[unit][persistence]") {
    Session session(Project{"Sections", 120'000, 1, {}});
    const auto added = session.commit(0, batch("markers.add \"Drop A\" 7680 3840\nmarkers.add \"Intro\" 0 7680\n"
                                               "markers.add \"Hit\" 7680 0\n"));
    REQUIRE(added.created.size() == 3);
    const auto& markers = added.state.project->markers;
    REQUIRE(markers.size() == 3);
    CHECK(markers[0].name == "Intro");
    CHECK(markers[1].name == "Drop A");
    CHECK(markers[2].name == "Hit");

    const auto drop = std::to_string(added.created[0]);
    const auto moved = session.commit(1, batch("markers.move " + drop + " 11520\nmarkers.resize " + drop +
                                               " 1920\nmarkers.rename " + drop + " \"Drop “B”\"\n"));
    CHECK(moved.state.project->markers.back() == Marker{{added.created[0]}, "Drop “B”", {11'520}, {1'920}});

    std::ostringstream saved;
    write_project(saved, *moved.state.project);
    std::istringstream reopened(saved.str());
    CHECK(read_project(reopened) == *moved.state.project);

    CHECK(session.undo(2).project->markers == markers);
    CHECK(session.redo(3).project->markers == moved.state.project->markers);
    const auto removed = session.commit(4, batch("markers.remove " + drop + "\n"));
    CHECK(removed.state.project->markers.size() == 2);
}

TEST_CASE("Invalid markers are refused without a change", "[unit][persistence]") {
    Session session(Project{"Sections", 120'000, 1, {}});
    for (const auto* record : {"markers.add \"\" 0 960\n", "markers.add \"A\" -1 960\n", "markers.add \"A\" 0 -1\n",
                               "markers.add \"A\" 999999999 2\n", "markers.add \"A\" 1000000000 0\n"})
        CHECK(code_of([&] { session.commit(0, batch(record)); }) == ErrorCode::invalid);
    CHECK(code_of([&] { session.commit(0, batch("markers.move 9 0\n")); }) == ErrorCode::missing);
    CHECK(session.snapshot().revision == 0);

    // Older formats have no markers, and stored markers keep their order.
    const std::string head = " \"x\" 5 1 3 0\nassets 1 1 0\ntempo 1 0 120000\nmeter 2 0 4 4\n";
    std::istringstream old("KJ-PROJECT 17\nproject" + head + "marker 1 \"A\" 0 960\nend\n");
    CHECK(code_of([&] { read_project(old); }) == ErrorCode::format);
    std::istringstream unordered("KJ-PROJECT 18\nproject" + head + "marker 1 \"A\" 960 960\nmarker 2 \"B\" 0 960\nend\n");
    CHECK(code_of([&] { read_project(unordered); }) == ErrorCode::invalid);
}

TEST_CASE("A section name resolves to one tick range", "[unit][audio]") {
    auto project = edited(Project{"Sections", 120'000, 1, {}},
        "tracks.add \"Lead\"\nmarkers.add \"Drop A\" 960 960\nmarkers.add \"Outro\" 1920 3840\nmarkers.add \"Hit\" 0 0\n"
        "markers.add \"Twice\" 0 960\nmarkers.add \"Twice\" 960 960\nmarkers.add \"Late\" 7680 960\n");
    const auto track = std::to_string(project.tracks.front().id.value);
    project = edited(project, "clips.add " + track + " \"Line\" 0 2880\n");

    const auto drop = section_range(project, "Drop A");
    CHECK(drop.start == Tick{960});
    CHECK(drop.end == Tick{1920});
    CHECK(section_range(project, "Outro").end == Tick{5760}); // Keeps its full section length past the last note.
    CHECK(code_of([&] { section_range(project, "drop a"); }) == ErrorCode::missing);
    for (const auto* name : {"Hit", "Twice", "Late"})
        CHECK(code_of([&] { section_range(project, name); }) == ErrorCode::invalid);
}

TEST_CASE("Combination carries markers", "[unit]") {
    const auto base = edited(Project{"Sections", 120'000, 1, {}}, "markers.add \"Verse\" 0 3840\nmarkers.add \"Old\" 3840 960\n");
    const auto verse = std::to_string(base.markers[0].id.value), old = std::to_string(base.markers[1].id.value);
    const auto ours = edited(base, "markers.resize " + verse + " 1920\n");
    const auto theirs = edited(base, "markers.rename " + verse + " \"Intro\"\nmarkers.remove " + old + "\nmarkers.add \"Drop\" 7680 960\n");
    const auto plan = combine_projects(base, ours, theirs, {}, empty_device_catalog);
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    std::string records;
    for (const auto& step : plan.steps) records += step.record + '\n';
    const auto combined = edited(ours, records);
    REQUIRE(combined.markers.size() == 2);
    CHECK(combined.markers[0].name == "Intro");
    CHECK(combined.markers[0].length == Tick{1920});
    CHECK(combined.markers[1].name == "Drop");
}

TEST_CASE("A marker edit leaves the workspace with unsaved changes", "[unit]") {
    ui::WorkspaceState state;
    CHECK_FALSE(state.dirty());
    state.commit({AddMarker{"Drop A", {0}, {3840}}});
    CHECK(state.dirty());
    state.history(false);
    CHECK_FALSE(state.dirty());
}
