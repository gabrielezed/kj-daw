// ADR-115 (#249): the sounds that the user keeps outside any project.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/sample_library.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

namespace {
using namespace kj;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;
using State = LibraryFolder::State;

struct Place {
    fs::path path = fs::canonical(fs::current_path()) / ("library-" + std::to_string(std::random_device{}()));
    fs::path own = path / "KJ" / "Samples", data = path / "KJ" / "Library";
    Place() { fs::create_directories(path); }
    ~Place() { std::error_code ignored; fs::remove_all(path, ignored); }

    std::string write(const fs::path& relative, float level, std::size_t frames = 800) const {
        const auto bytes = AssetMedia::create(8000, 1, std::vector<float>(frames, level))->encoded();
        fs::create_directories((path / relative).parent_path());
        std::ofstream(path / relative, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return sha256(bytes);
    }
};

ErrorCode failure(const auto& action) {
    try { action(); } catch (const Error& error) { return error.code; }
    FAIL("The action did not fail");
    return {};
}

std::vector<std::string> names(const SampleLibrary& library, const LibraryFilter& filter = {}) {
    std::vector<std::string> result;
    for (const auto& sound : library.list(filter)) result.push_back(sound.name);
    return result;
}
using Names = std::vector<std::string>;

std::string page(const SampleLibrary& library, std::uint64_t offset = 0, std::size_t limit = 100) {
    std::ostringstream out;
    write_library_page(out, library, {}, offset, limit);
    return out.str();
}
} // namespace

TEST_CASE("The library lists the sounds of every folder and keeps them after a restart", "[unit][persistence]") {
    const Place place;
    const auto kick = place.write("Drums/Kicks/Deep Kick.wav", 0.5f);
    place.write("Drums/Snare.wav", 0.4f);
    place.write("Loops/Break 92.WAV", 0.3f, 8000);
    place.write("Loops/Copy of kick.wav", 0.5f);
    std::ofstream(place.path / "Loops/notes.txt") << "not a sound";
    {
        SampleLibrary library(place.own, place.data);
        CHECK(library.list().empty());
        CHECK(library.folders().size() == 1);
        library.add_folder(place.path / "Drums");
        library.add_folder(place.path / "Loops");
        CHECK(failure([&] { library.add_folder(place.path / "Loops"); }) == ErrorCode::conflict);
        CHECK(failure([&] { library.add_folder(place.path / "Absent"); }) == ErrorCode::missing);
        library.scan();
        CHECK(names(library) == Names{"Break 92", "Deep Kick", "Snare"});
        const auto sound = library.find(kick);
        CHECK(sound.source == "Drums");
        CHECK(sound.folder == "Kicks");
        CHECK(sound.copies == 2);
        CHECK(sound.facts == SoundFacts{8000, 1, 800});
        CHECK_FALSE(sound.own);
        CHECK(names(library, {"kick", {}}) == Names{"Deep Kick"});
        CHECK(names(library, {"KICKS deep", {}}) == Names{"Deep Kick"});
        CHECK(names(library, {{}, "Loops"}) == Names{"Break 92", "Copy of kick"});
        CHECK(failure([&] { static_cast<void>(library.list({{}, "Nowhere"})); }) == ErrorCode::missing);
        // Agents read this text. It never says where the folders are.
        CHECK_THAT(page(library), !ContainsSubstring(place.path.filename().string()));
        CHECK_THAT(page(library, 1, 1), ContainsSubstring("\"total\":3,\"offset\":1,\"nextOffset\":2"));
    }
    SampleLibrary again(place.own, place.data);
    CHECK(again.folders().size() == 3);
    again.scan();
    CHECK(again.progress().read == 0); // Nothing changed, so no file was read twice.
    CHECK(again.list().size() == 3);
    again.remove_folder(place.path / "Drums");
    CHECK(names(again) == Names{"Break 92", "Copy of kick"});
    again.scan();
    CHECK(again.list().size() == 2);
    CHECK(fs::exists(place.path / "Drums/Snare.wav"));
}

TEST_CASE("A folder that is gone or damaged does not stop the others", "[unit][persistence]") {
    const Place place;
    const auto pad = place.write("Disk/Pad.wav", 0.2f);
    place.write("Local/Bass.wav", 0.6f);
    std::ofstream(place.path / "Local/broken.wav") << "RIFF but no audio";
    SampleLibrary library(place.own, place.data);
    library.add_folder(place.path / "Disk");
    library.add_folder(place.path / "Local");
    library.scan();
    auto folders = library.folders();
    CHECK(folders[1].state == State::found);
    CHECK(folders[2].state == State::incomplete);
    CHECK(folders[2].problem == "1 file could not be read");
    fs::rename(place.path / "Disk", place.path / "Unplugged");
    library.scan();
    folders = library.folders();
    CHECK(folders[1].state == State::missing);
    CHECK_FALSE(library.find(pad).available);
    CHECK(library.list().size() == 2);
    CHECK(failure([&] { static_cast<void>(library.load(pad)); }) == ErrorCode::missing);
    fs::rename(place.path / "Unplugged", place.path / "Moved");
    library.change_folder(place.path / "Disk", place.path / "Moved");
    library.scan();
    CHECK(library.find(pad).available);

    // Without its index the library reads the files again. A damaged folder list loses only the list.
    std::ofstream(place.data / "index", std::ios::app) << "x";
    SampleLibrary rebuilt(place.own, place.data);
    rebuilt.scan();
    CHECK(rebuilt.list().size() == 2);
    std::ofstream(place.data / "folders", std::ios::app) << "x";
    CHECK(SampleLibrary(place.own, place.data).folders().size() == 1);
    CHECK(fs::exists(place.path / "Moved/Pad.wav"));
}

TEST_CASE("Folders inside each other list each file once and links are not followed", "[unit][persistence]") {
    const Place place;
    place.write("All/One.wav", 0.1f);
    place.write("All/Inner/Two.wav", 0.2f);
    place.write("Secret/Three.wav", 0.3f);
    std::error_code unsupported;
    fs::create_directory_symlink(place.path / "Secret", place.path / "All/Link", unsupported);
    if (!unsupported) fs::create_symlink(place.path / "Secret/Three.wav", place.path / "All/Three.wav", unsupported);
    SampleLibrary library(place.own, place.data);
    library.add_folder(place.path / "All");
    library.scan();
    CHECK(names(library) == Names{"One", "Two"});
    library.add_folder(place.path / "All/Inner");
    library.scan();
    CHECK(library.list({{}, "All"}).size() == 1);
    CHECK(library.list({{}, "Inner"}).size() == 1);
    for (const auto& sound : library.list()) CHECK(sound.copies == 1);
    library.remove_folder(place.path / "All/Inner");
    library.scan();
    CHECK(library.list({{}, "All"}).size() == 2);
}

TEST_CASE("KJ adds and removes sounds only in its own folder", "[unit][persistence]") {
    const Place place;
    const auto theirs = place.write("Mine/Vox.wav", 0.7f);
    SampleLibrary library(place.own, place.data);
    library.add_folder(place.path / "Mine");
    library.scan();
    const auto content = AssetMedia::create(8000, 1, std::vector<float>(400, 0.25f));
    const auto added = library.add(*content, "Dusty: loop/1");
    CHECK(added.added);
    CHECK(added.sound.own);
    CHECK(added.sound.source == std::string(own_library_folder_name));
    CHECK(added.sound.name == "Dusty- loop-1");
    CHECK(fs::exists(place.own / "Dusty- loop-1.wav"));
    CHECK_FALSE(library.add(*content, "Again").added);
    CHECK(library.add(*AssetMedia::create(8000, 1, std::vector<float>(400, 0.26f)), "Dusty- loop-1").sound.name == "Dusty- loop-1 2");
    // A sound of another folder gets its own copy here, which can be removed again.
    const auto copy = library.add(*library.load(theirs).content, "Vox");
    CHECK(copy.added);
    CHECK(copy.sound.copies == 2);
    library.scan();
    CHECK(library.list().size() == 3);
    CHECK(library.remove(theirs).copies == 2);
    CHECK(fs::exists(place.own / "Removed/Vox.wav"));
    CHECK(fs::exists(place.path / "Mine/Vox.wav"));
    CHECK(failure([&] { library.remove(theirs); }) == ErrorCode::invalid);
    CHECK(failure([&] { library.remove(std::string(64, '0')); }) == ErrorCode::missing);
    library.scan();
    CHECK(library.find(theirs).copies == 1);
    CHECK(library.list({{}, std::string(own_library_folder_name)}).size() == 2);
}

TEST_CASE("A sound of the library becomes a complete part of the project", "[unit][contract]") {
    const Place place;
    const auto hit = place.write("Kit/Hit.wav", 0.5f);
    SampleLibrary library(place.own, place.data);
    library.add_folder(place.path / "Kit");
    library.scan();
    MediaServices media;
    media.library = [&](std::string_view id) {
        auto loaded = library.load(id);
        return LibraryAudio{std::move(loaded.name), std::move(loaded.content)};
    };
    const auto edit = [](const std::string& lines) {
        std::istringstream text("KJ-EDIT 1\n" + lines);
        return read_batch(text);
    };
    Session session(Project{"Song", 120'000, 1, {}}, empty_device_catalog, media);
    const auto batch = edit("assets.add-from-library " + hit + "\nassets.add-from-library " + hit + " \"Second\"\n");
    CHECK(session.preview(0, batch).state.project->assets.size() == 2);
    auto state = session.commit(0, batch).state;
    CHECK(state.project->assets[0].name == "Hit");
    CHECK(state.project->assets[1].name == "Second");
    CHECK(state.project->assets[0].metadata.digest == hit);
    CHECK(session.undo(state.revision).project->assets.empty());
    state = session.redo(state.revision + 1);
    save_project(place.path / "Song.kj", *state.project);
    fs::remove_all(place.path / "Kit");
    const auto opened = load_project(place.path / "Song.kj");
    CHECK(opened.assets[0].content);

    // A batch with one unknown sound adds none.
    const auto wrong = edit("assets.add-from-library " + hit + "\nassets.add-from-library " + std::string(64, '0') + "\n");
    CHECK(failure([&] { session.commit(state.revision, wrong); }) == ErrorCode::missing);
    Session plain(Project{"Other", 120'000, 1, {}});
    CHECK(failure([&] { plain.commit(0, edit("assets.add-from-library " + hit + "\n")); }) == ErrorCode::invalid);
}

TEST_CASE("A file that changed after the scan is refused until the next one", "[unit][persistence]") {
    const Place place;
    const auto first = place.write("Kit/Hit.wav", 0.5f);
    SampleLibrary library(place.own, place.data);
    library.add_folder(place.path / "Kit");
    library.scan();
    const auto second = place.write("Kit/Hit.wav", 0.6f, 900);
    CHECK(failure([&] { static_cast<void>(library.load(first)); }) == ErrorCode::conflict);
    library.start_scan();
    library.start_scan();
    for (int i = 0; i < 1000 && library.progress().running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(library.load(second).content->metadata().frames == 900);
    CHECK(failure([&] { static_cast<void>(library.find(first)); }) == ErrorCode::missing);
}
