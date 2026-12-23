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
