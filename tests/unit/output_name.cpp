#include <kj/foundation.hpp>
#include <kj/output_name.hpp>

#include "core/WorkspaceState.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <random>

using namespace kj;
namespace fs = std::filesystem;

namespace {
struct Folder {
    fs::path path = fs::temp_directory_path() / ("kj-output-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directory(path); }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};
std::string text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}
} // namespace

TEST_CASE("A proposed output name is one portable file name", "[unit]") {
    CHECK(output_file_name("Glass Amen", ".kj") == "Glass Amen.kj");
    CHECK(output_file_name("Glass Amen.KJ", ".kj") == "Glass Amen.KJ");
    CHECK(output_file_name("Mix v1.2", ".wav") == "Mix v1.2.wav");
    CHECK(output_file_name("Città è già", ".wav") == "Città è già.wav");
    CHECK(output_file_name("Console", ".wav") == "Console.wav");
    for (const auto* name : {"", " ", "../up", "C:\\Users\\x", "folder/x", "a:stream", "what?", "*", ".hidden", "..",
                             "trail.", "trail ", " lead", "CON", "nul.wav", "com1", "LPT9.kj", "bad\nline", "\xff"})
        CHECK_THROWS_AS(output_file_name(name, ".wav"), Error);
    CHECK_THROWS_AS(output_file_name(std::string(121, 'a'), ".wav"), Error);
}

TEST_CASE("An existing output is never proposed again", "[unit]") {
    const Folder folder;
    CHECK(available_output(folder.path, "Mix.wav") == folder.path / "Mix.wav");
    std::ofstream(folder.path / "Mix.wav") << "taken";
    fs::create_directory(folder.path / "Mix 2.wav");
    CHECK(available_output(folder.path, "Mix.wav") == folder.path / "Mix 3.wav");
    // Leftover media of a deleted project would otherwise join the new one.
    fs::create_directory(folder.path / "Song.kj.kj-assets");
    CHECK(available_output(folder.path, "Song.kj") == folder.path / "Song 2.kj");
}

TEST_CASE("A create-only save keeps an existing project", "[unit][persistence]") {
    const Folder folder;
    const auto path = folder.path / "Song.kj";
    save_project(path, Project{"First", 120'000, 1, {}});
    ui::WorkspaceState state;
    state.commit({AddTrack{"Lead"}});
    CHECK_THROWS_AS(state.save(path, true), Error);
    CHECK(load_project(path).name == "First");
    CHECK(state.path.empty());
    CHECK(state.dirty());
    const auto fresh = folder.path / "Song 2.kj";
    state.save(fresh, true);
    CHECK_FALSE(state.dirty());
    CHECK(load_project(fresh).tracks.size() == 1);
    state.commit({AddTrack{"Bass"}});
    state.save(state.path, true); // The project's own file is not a new destination.
    CHECK(load_project(fresh).tracks.size() == 2);
}

TEST_CASE("Saving an older project updates its own file and keeps the original beside it", "[unit][persistence]") {
    const Folder folder;
    const auto path = folder.path / "Song.kj", kept = folder.path / "Song.kj.format-23.bak";
    fs::copy_file(fs::path(KJ_TEST_FIXTURES) / "lantern-crossing-v23.kj", path);
    const auto original = text(path);
    const auto open = [&](ui::WorkspaceState& state) {
        auto owner = std::make_shared<ProjectStorage>(path);
        auto content = owner->open();
        CHECK(content.saved_format == 23);
        state.replace(std::move(*content.saved), owner->path(), owner);
        CHECK_FALSE(state.save_as_required());
        CHECK_FALSE(fs::exists(kept)); // Opening alone writes nothing beside the project.
        state.commit({AddTrack{"New"}});
    };
    SECTION("the first save keeps one copy and later saves none") {
        ui::WorkspaceState state;
        open(state);
        const auto edited = *state.view.project;
        state.save(state.path);
        CHECK_FALSE(state.dirty());
        CHECK(ProjectStorage::snapshot_id(load_project(path)) == ProjectStorage::snapshot_id(edited));
        CHECK(text(kept) == original);
        state.commit({AddTrack{"Newer"}});
        state.save(state.path);
        CHECK(text(kept) == original);
        CHECK_FALSE(fs::exists(folder.path / "Song.kj.format-23-2.bak"));
    }
    SECTION("a different file with that name is not replaced") {
        ui::WorkspaceState state;
        open(state);
        std::ofstream(kept, std::ios::binary) << "someone else's";
        state.save(state.path);
        CHECK(text(kept) == "someone else's");
        CHECK(text(folder.path / "Song.kj.format-23-2.bak") == original);
    }
    SECTION("a copy from an interrupted save is used again") {
        ui::WorkspaceState state;
        open(state);
        fs::copy_file(path, kept);
        state.save(state.path);
        CHECK(text(kept) == original);
        CHECK_FALSE(fs::exists(folder.path / "Song.kj.format-23-2.bak"));
    }
}

TEST_CASE("A new project folder is created once and never shared", "[unit][files]") {
    const Folder folder;
    const auto projects = folder.path / "KJ Projects"; // The parent need not exist yet.
    const auto song = available_folder(projects, "Glass");
    CHECK(song == projects / "Glass");
    CHECK_FALSE(std::filesystem::exists(projects));
    create_new_folder(song);
    CHECK(std::filesystem::is_directory(song));
    CHECK_THROWS_AS(create_new_folder(song), Error);
    CHECK(available_folder(projects, "Glass") == projects / "Glass 2");

    CHECK_FALSE(holds_project(song));
    std::ofstream(song / "Mix.wav") << "audio";
    CHECK_FALSE(holds_project(song));
    std::ofstream(song / "Glass.KJ") << "project";
    CHECK(holds_project(song));
    CHECK(holds_project(projects / "Absent"));

    std::ofstream(folder.path / "file") << "taken";
    CHECK_THROWS_AS(create_new_folder(folder.path / "file"), Error);
    CHECK_THROWS_AS(create_new_folder(folder.path / "file" / "Song"), Error);
}
