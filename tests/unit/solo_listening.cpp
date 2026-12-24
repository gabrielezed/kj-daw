// ADR-073: Solo is what the musician listens to, not an edit of the song.
#include <kj/persistence.hpp>
#include <kj/project_diff.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

namespace {
using namespace kj;

struct Song {
    Session session{Project{"Solo", 120'000, 1, {}}};
    TrackId drums{add("Drums")}, bass{add("Bass")};

    TrackId add(const char* name) { return {edit(AddTrack{name}).created.front()}; }
    EditResult edit(Command command) { return session.commit(session.snapshot().revision, std::span(&command, 1)); }
    Revision revision() const { return session.snapshot().revision; }
    const TrackMix& mix(std::size_t track) const { return session.snapshot().project->tracks[track].mix; }
};
} // namespace

TEST_CASE("Solo keeps the revision and the undo history", "[contract][history]") {
    Song song;
    const auto base = song.revision();
    const auto steps = song.session.history().undo.size();
    const auto result = song.edit(SetTrackSolo{song.bass, true});
    CHECK(result.solo_changed);
    CHECK(result.state.revision == base);
    CHECK(result.state.project->tracks[1].mix.solo);
    CHECK(song.mix(1).solo);
    CHECK(song.session.history().undo.size() == steps);
    // An agent that read at `base` can still commit.
    CHECK_NOTHROW(song.session.commit(base, std::array<Command, 1>{SetTrackGain{song.drums, -300}}));
    CHECK(song.revision() == base + 1);
    CHECK(song.mix(1).solo);
    // The same switch again changes nothing.
    CHECK_FALSE(song.edit(SetTrackSolo{song.bass, true}).solo_changed);
}

TEST_CASE("Previewing Solo leaves the session alone", "[contract]") {
    Song song;
    const Command solo = SetTrackSolo{song.bass, true};
    const auto candidate = song.session.preview(song.revision(), std::span(&solo, 1));
    CHECK(candidate.solo_changed);
    CHECK(candidate.state.revision == song.revision());
    CHECK(candidate.state.project->tracks[1].mix.solo);
    CHECK_FALSE(song.mix(1).solo);
}

TEST_CASE("Undo and redo keep what the musician listens to", "[contract][history]") {
    Song song;
    song.edit(SetTrackMute{song.drums, true});
    song.edit(SetTrackSolo{song.bass, true});
    song.session.undo(song.revision());
    CHECK_FALSE(song.mix(0).mute);
    CHECK(song.mix(1).solo);
    // Solo does not clear redo either.
    song.edit(SetTrackSolo{song.bass, false});
    REQUIRE(song.session.can_redo());
    song.session.redo(song.revision());
    CHECK(song.mix(0).mute);
    CHECK_FALSE(song.mix(1).solo);
}

TEST_CASE("Mute stays an edit and a mixed batch is one step", "[contract][history]") {
    Song song;
    const auto base = song.revision();
    const std::array<Command, 2> batch{SetTrackMute{song.drums, true}, SetTrackSolo{song.bass, true}};
    const auto result = song.session.commit(base, batch);
    CHECK(result.state.revision == base + 1);
    CHECK(result.solo_changed);
    song.session.undo(song.revision());
    CHECK_FALSE(song.mix(0).mute);
    CHECK(song.mix(1).solo);
}

TEST_CASE("A session answers for a bounded number of earlier revisions", "[contract]") {
    Song song;
    const auto base = song.revision();
    song.edit(SetTrackMute{song.drums, true});
    song.session.undo(song.revision());
    song.edit(RenameTrack{song.bass, "Sub"});
    REQUIRE(song.session.past(base));
    const auto diff = diff_projects(*song.session.past(base), *song.session.snapshot().project);
    REQUIRE(diff.changes.size() == 1);
    CHECK(diff.changes[0].key == "track:" + std::to_string(song.bass.value));
    CHECK(song.session.past(base + 1)->tracks[0].mix.mute);
    CHECK(song.session.past(song.revision()) == song.session.snapshot().project);
    CHECK_FALSE(song.session.past(song.revision() + 1));
    for (std::size_t i = 0; i < past_capacity; ++i) song.edit(SetTrackGain{song.drums, -1 - static_cast<int>(i)});
    CHECK_FALSE(song.session.past(base));
    CHECK(song.session.past(song.revision() - past_capacity));
}

TEST_CASE("The file remembers Solo and a version does not depend on it", "[contract][persistence]") {
    Song song;
    const auto plain = ProjectStorage::snapshot_id(*song.session.snapshot().project);
    song.edit(SetTrackSolo{song.bass, true});
    const auto& project = *song.session.snapshot().project;
    CHECK(ProjectStorage::snapshot_id(project) == plain);
    std::stringstream file;
    write_project(file, project);
    CHECK(read_project(file).tracks[1].mix.solo);
}
