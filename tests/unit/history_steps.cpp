// #77: several commits form one named undo step, and undo reaches further back.
#include <kj/persistence.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <random>

namespace {
using namespace kj;
constexpr auto any = std::numeric_limits<std::size_t>::max();

Snapshot add(Session& session, const char* name, const HistoryStep& step) {
    return session.commit(session.snapshot().revision, std::array<Command, 1>{AddTrack{name}}, any, step).state;
}
Snapshot add(Session& session, const char* name) {
    return session.commit(session.snapshot().revision, std::array<Command, 1>{AddTrack{name}}).state;
}
std::size_t undo(Session& session) { return session.undo(session.snapshot().revision).project->tracks.size(); }
std::size_t redo(Session& session) { return session.redo(session.snapshot().revision).project->tracks.size(); }
} // namespace

TEST_CASE("Commits that repeat a step name undo and redo together", "[contract][history]") {
    Session session(Project{"Steps", 120'000, 1, {}});
    add(session, "Musician");
    const HistoryStep agent{1, "Agent arrangement"};
    // More batches than the history holds: the musician's own step must survive.
    for (std::size_t i = 0; i < history_capacity + 8; ++i) add(session, "Part", agent);
    CHECK(session.step_name(false) == "Agent arrangement");
    CHECK(session.history().undo.size() == 2);
    CHECK(undo(session) == 1);
    CHECK(session.step_name(false).empty());
    CHECK(session.step_name(true) == "Agent arrangement");
    CHECK(redo(session) == history_capacity + 9);
    CHECK(session.step_name(false) == "Agent arrangement");
    undo(session);
    CHECK(undo(session) == 0);
}

TEST_CASE("Anything else closes a named step", "[contract][history]") {
    Session session(Project{"Steps", 120'000, 1, {}});
    const HistoryStep agent{1, "Agent"};
    add(session, "A", agent);

    SECTION("an edit in between") {
        add(session, "Musician");
        add(session, "B", agent);
        CHECK(undo(session) == 2);
        CHECK(undo(session) == 1);
        CHECK(undo(session) == 0);
    }
    SECTION("another owner, such as a new connection") {
        add(session, "B", {2, "Agent"});
        CHECK(undo(session) == 1);
    }
    SECTION("another name") {
        add(session, "B", {1, "Mix"});
        CHECK(session.step_name(false) == "Mix");
        CHECK(undo(session) == 1);
    }
    SECTION("undo and redo") {
        undo(session);
        redo(session);
        add(session, "B", agent);
        CHECK(undo(session) == 1);
    }
    SECTION("a rejected or empty commit does not") {
        CHECK_THROWS_AS(session.commit(1, std::array<Command, 1>{RemoveTrack{{99}}}, any, agent), Error);
        CHECK(session.commit(1, std::array<Command, 1>{SetTempo{120'000}}, any, agent).state.revision == 1);
        add(session, "B", agent);
        CHECK(undo(session) == 0);
    }
}

TEST_CASE("Step names are bounded", "[contract][history]") {
    Session session(Project{"Steps", 120'000, 1, {}});
    CHECK_THROWS_AS(add(session, "A", {0, "Agent"}), Error);
    CHECK_THROWS_AS(add(session, "A", {1, ""}), Error);
    CHECK_THROWS_AS(add(session, "A", {1, "line\nbreak"}), Error);
    CHECK_THROWS_AS(add(session, "A", {1, std::string(max_step_name_bytes + 1, 'x')}), Error);
    CHECK(session.snapshot().revision == 0);
}

TEST_CASE("Undo depth is bounded in memory and in the saved file", "[unit][history]") {
    Session session(Project{"Depth", 120'000, 1, {}});
    for (std::size_t i = 0; i < history_capacity + 5; ++i) add(session, "Track");
    const auto history = session.history();
    CHECK(history.undo.size() == history_capacity);

    const auto folder = std::filesystem::current_path() / ("history-steps-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directory(folder);
    {
        ProjectStorage storage(folder / "Depth.kj");
        storage.save(*session.snapshot().project);
        storage.save_undo({history.undo, history.redo});
        const auto saved = storage.load_undo();
        REQUIRE(saved);
        CHECK(saved->undo.size() == 32);
        CHECK(*saved->undo.back() == *history.undo.back());
    }
    std::filesystem::remove_all(folder);
}

TEST_CASE("Large projects keep fewer steps within the memory budget", "[unit][history]") {
    Project project{"Large", 120'000, 1, {}};
    MidiSource source{{1}, "Notes", {960}, {}};
    for (std::uint64_t i = 0; i < 90'000; ++i) source.notes.push_back({{i + 1}, {{0}, {1}, 60, 100}});
    project.sources.push_back(std::move(source));
    project.next_id = 90'001;
    project.next_source_id = 2;
    Session session(std::move(project));
    for (unsigned i = 0; i < 100; ++i)
        session.commit(i, std::array<Command, 1>{SetTempo{100'000 + i}});
    const auto kept = session.history().undo.size();
    CHECK(kept >= history_floor);
    CHECK(kept < 100);
}
