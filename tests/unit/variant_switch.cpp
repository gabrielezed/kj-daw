// HISTORY-006: other music takes the place of the open music as one undo step that also returns to its variant.
#include "core/WorkspaceState.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <random>
#include <sstream>

using namespace kj;
using kj::ui::WorkspaceState;
namespace fs = std::filesystem;

namespace {
struct Folder {
    fs::path path = fs::temp_directory_path() / ("kj-switch-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directories(path); path = fs::canonical(path); }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

// A saved song with the variants Main (Drums) and Heavy (Drums, Guitar). Main is open.
struct Song {
    Song() {
        state.replace(Project{"Song", 120'000, 1, {}});
        state.commit({AddTrack{"Drums"}});
        state.save(folder.path / "Song.kj");
        main = store().checkpoint(*state.view.project, "Main idea", "test").id;
        store().create_variant("Heavy", {});
        state.commit({AddTrack{"Guitar"}});
        heavy = store().checkpoint(*state.view.project, "Heavy idea", "test").id;
        store().select_variant("Main");
        state.replace(store().open_version(main), state.path, state.writer());
    }
    ProjectStorage& store() { return *state.writer(); }
    std::string variant() { return store().versions().current; }
    std::size_t tracks() const { return state.view.project->tracks.size(); }
    void go(const std::string& name, const std::string& checkpoint) {
        store().checkpoint(*state.view.project, "Before", "test");
        state.switch_music(store().open_version(checkpoint), {name, checkpoint, {}}, "Variant: " + name);
    }
    Folder folder;
    WorkspaceState state;
    std::string main, heavy;
};
} // namespace

TEST_CASE("Switching variant is one undo step that returns to the variant", "[unit][history]") {
    Song song;
    auto& state = song.state;
    state.commit({AddTrack{"Bass"}});
    const auto generation = state.generation;
    const auto before = state.view;
    song.go("Heavy", song.heavy);
    CHECK(state.generation == generation); // The open session goes on.
    CHECK(state.view.revision == before.revision + 1);
    CHECK(song.variant() == "Heavy");
    CHECK(state.view.project->tracks.back().name == "Guitar");
    CHECK(state.step_name(false) == "Variant: Heavy");
    CHECK(state.step_changes_music(false));

    state.commit({AddTrack{"Keys"}});
    CHECK_FALSE(state.step_changes_music(false));
    state.history(false);
    CHECK(song.variant() == "Heavy");
    state.history(false);
    CHECK(song.variant() == "Main");
    CHECK(state.view.project->tracks.back().name == "Bass");
    state.history(false); // The steps before the switch are still there.
    CHECK(song.tracks() == 1);

    state.history(true);
    CHECK(state.step_name(true) == "Variant: Heavy");
    state.history(true);
    CHECK(song.variant() == "Heavy");
    state.history(true);
    CHECK(state.view.project->tracks.back().name == "Keys");
}

TEST_CASE("Opening a version is undone with the variant unchanged", "[unit][history]") {
    Song song;
    auto& state = song.state;
    state.commit({AddTrack{"Bass"}});
    song.store().checkpoint(*state.view.project, "Later", "test");
    state.switch_music(song.store().open_version(song.main), {"Main", {}, song.main}, "Open Version");
    CHECK(state.version_base == song.main);
    CHECK(song.tracks() == 1);
    state.history(false);
    CHECK(state.version_base.empty());
    CHECK(song.tracks() == 2);
    state.history(true);
    CHECK(state.version_base == song.main);
    CHECK(song.variant() == "Main");
}

TEST_CASE("New entities after a switch never reuse an ID of either variant", "[unit][history]") {
    Song song;
    auto& state = song.state;
    for (int i = 0; i < 5; ++i) state.commit({AddTrack{"Extra"}});
    const auto next = state.view.project->next_id;
    song.go("Heavy", song.heavy);
    CHECK(state.view.project->next_id == next);
    CHECK(state.commit({AddTrack{"Keys"}}).front() >= next);
    const auto raised = state.view.project->next_id;
    state.history(false);
    state.history(false);
    CHECK(state.view.project->next_id == raised);
}

TEST_CASE("Switching back and forth adds no checkpoints", "[unit][history]") {
    Song song;
    song.state.commit({AddTrack{"Bass"}});
    song.go("Heavy", song.heavy);
    const auto count = song.store().versions().checkpoints.size();
    // The raised ID counters are not a change of the music.
    CHECK(song.store().holds(song.heavy, *song.state.view.project));
    CHECK_FALSE(song.store().holds(song.main, *song.state.view.project));
    for (int i = 0; i < 3; ++i) {
        song.go("Main", song.state.writer()->versions().variants.front().head);
        song.go("Heavy", song.heavy);
    }
    CHECK(song.store().versions().checkpoints.size() == count);
}

TEST_CASE("Undoing a switch follows renamed and removed variants", "[unit][history]") {
    Song song;
    auto& state = song.state;
    song.go("Heavy", song.heavy);
    SECTION("renamed") {
        state.rename_variant("Main", "First");
        state.history(false);
        CHECK(song.variant() == "First");
        CHECK(song.store().versions().variants.size() == 2);
    }
    SECTION("removed") {
        song.store().remove_variant("Main");
        state.history(false);
        CHECK(song.variant() == "Main");
        const auto versions = song.store().versions();
        CHECK(std::ranges::find(versions.variants, "Main", &Variant::name)->head == song.main);
    }
}

TEST_CASE("A switch that fails changes neither the music nor the variant", "[unit][history]") {
    Song song;
    auto& state = song.state;
    const auto before = state.view;
    auto broken = song.store().open_version(song.heavy);
    broken.tracks.back().id = broken.tracks.front().id;
    CHECK_THROWS_AS(state.switch_music(std::move(broken), {"Heavy", song.heavy, {}}, "Variant: Heavy"), Error);
    CHECK(state.view.project == before.project);
    CHECK(state.view.revision == before.revision);
    CHECK(song.variant() == "Main");
    CHECK_FALSE(state.history_available(false));
    CHECK_THROWS_AS(state.switch_music(song.store().open_version(song.heavy), {"Heavy", song.heavy, {}}, std::string(65, 'a')), Error);
    CHECK(song.variant() == "Main");
}

TEST_CASE("The owner of playback hears about every switch and may refuse it", "[unit][history]") {
    Song song;
    auto& state = song.state;
    std::string heard;
    bool recording = false;
    state.music_changing = [&](bool begins) {
        heard += begins ? "b" : "f";
        if (begins && recording) throw Error(ErrorCode::conflict, "Stop recording");
    };
    state.changed = [&] { heard += "p"; };
    state.music_changed = [&] { heard += "c"; };
    song.go("Heavy", song.heavy);
    CHECK(heard == "bpc");
    state.history(false);
    CHECK(heard == "bpcbpc");
    heard.clear();
    state.commit({AddTrack{"Bass"}});
    state.history(false);
    CHECK(heard == "pp");
    heard.clear();
    CHECK_THROWS_AS(state.switch_music(song.store().open_version(song.heavy), {"Heavy", song.heavy, {}}, std::string(65, 'a')), Error);
    CHECK(heard == "bf");
    recording = true;
    const auto revision = state.view.revision;
    CHECK_THROWS_AS(song.go("Heavy", song.heavy), Error);
    CHECK(state.view.revision == revision);
    CHECK(song.variant() == "Main");
}

TEST_CASE("Saved undo stays within the open variant", "[unit][history]") {
    Song song;
    auto& state = song.state;
    state.commit({AddTrack{"Bass"}});
    song.go("Heavy", song.heavy);
    state.commit({AddTrack{"Keys"}});
    state.commit({AddTrack{"Choir"}});
    state.save(state.path);
    auto entries = song.store().load_undo();
    REQUIRE(entries);
    REQUIRE(entries->undo.size() == 2);
    CHECK(entries->undo.front()->tracks.back().name == "Guitar");

    // From before the switch, redo reaches only the steps of this variant.
    for (int i = 0; i < 4; ++i) state.history(false);
    state.save(state.path);
    entries = song.store().load_undo();
    REQUIRE(entries);
    REQUIRE(entries->redo.size() == 1);
    CHECK(entries->redo.front()->tracks.back().name == "Bass");
}

TEST_CASE("Save As keeps the steps and leaves the variants of the first file alone", "[unit][history]") {
    Song song;
    auto& state = song.state;
    song.go("Heavy", song.heavy);
    state.save(song.folder.path / "Copy.kj");
    CHECK_FALSE(state.step_changes_music(false));
    state.history(false);
    CHECK(song.tracks() == 1);
    // The save keeps its first moment there.
    CHECK(song.store().versions().variants.size() == 1);
    CHECK(song.store().versions().checkpoints.size() == 1);
}
