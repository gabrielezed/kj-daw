#include "core/Autosaver.hpp"

#include <kj/asset_media.hpp>
#include <kj/media_services.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <fstream>
#include <thread>

using namespace kj;
using namespace kj::ui;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
struct Folder {
    Folder() : path(fs::temp_directory_path() / ("kj-autosave-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        fs::create_directories(path);
        path = fs::canonical(path); // Windows runners name it in the short form.
        root = path / "Autosave";
    }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
    fs::path path, root;
};

std::string bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::vector<fs::path> copies(const fs::path& folder) {
    std::vector<fs::path> result;
    for (const auto& entry : fs::directory_iterator(folder)) if (entry.path().extension() == ".kjautosave") result.push_back(entry.path());
    std::ranges::sort(result);
    return result;
}

Project named(const std::string& name) { return {name, 120'000, 1, {}}; }

// Drives an autosaver with a clock of its own.
struct Desk {
    explicit Desk(const fs::path& root, std::chrono::milliseconds interval = 2min) : saver(root) { saver.set_interval(interval); }
    void pass(std::chrono::milliseconds time) {
        now += time;
        saver.tick(state, now);
        settle();
    }
    void settle() {
        for (int i = 0; i < 5000 && saver.busy(); ++i) {
            std::this_thread::sleep_for(1ms);
            saver.tick(state, now);
        }
        REQUIRE_FALSE(saver.busy());
    }
    void edit(const std::string& track) { state.commit({AddTrack{track}}); }
    WorkspaceState state;
    Autosaver saver;
    Autosaver::Clock::time_point now{};
};

std::shared_ptr<const AudioAssetContent> tone(float level) {
    return AssetMedia::create(48'000, 1, std::vector<float>(4800, level));
}
} // namespace

TEST_CASE("A copy follows the first unsaved change by one interval and changes nothing in the project", "[persistence][autosave]") {
    Folder dir;
    {
        Desk desk(dir.root);
        desk.pass(10min);
        CHECK_FALSE(fs::exists(dir.root)); // Nothing to protect.
        desk.edit("Bass");
        desk.pass(0ms);
        const auto view = desk.state.view;
        desk.pass(119s);
        CHECK_FALSE(fs::exists(dir.root));
        desk.pass(1s);
        CHECK(desk.state.view.project == view.project);
        CHECK(desk.state.view.revision == view.revision);
        CHECK(desk.state.dirty());
        CHECK(desk.state.history_available(false));
        CHECK(list_autosaves(dir.root).empty()); // This KJ is still running.
        desk.edit("Lead");
        desk.pass(0ms);
        desk.pass(1min); // Lost: later than the last copy.
        CHECK_FALSE(desk.saver.take_error());
    }
    const auto found = list_autosaves(dir.root);
    REQUIRE(found.size() == 1);
    CHECK(found[0].source.name == "Untitled");
    CHECK(found[0].source.project.empty());
    const auto recovered = AutosaveSession::open(dir.root, found[0].id).load();
    REQUIRE(recovered.project.tracks.size() == 1);
    CHECK(recovered.project.tracks[0].name == "Bass");
}

TEST_CASE("The project file stays untouched and a save removes the copies", "[persistence][autosave]") {
    Folder dir;
#ifdef _WIN32 // Windows allows no quotation mark in a file name.
    const auto file = dir.path / fs::path(u8"Citt\u00e0 'notte'.kj");
#else
    const auto file = dir.path / fs::path(u8"Citt\u00e0 \"notte\".kj");
#endif
    Desk desk(dir.root);
    desk.edit("Bass");
    desk.state.save(file);
    const auto saved = bytes(file);
    desk.edit("Lead");
    desk.pass(0ms);
    desk.pass(2min);
    CHECK(bytes(file) == saved);
    REQUIRE(std::distance(fs::directory_iterator(dir.root), {}) == 1);

    SECTION("Save") {
        desk.state.save(file);
        desk.pass(0ms);
        CHECK(fs::is_empty(dir.root));
    }
    SECTION("A save followed at once by another edit still starts over") {
        desk.state.save(file);
        desk.edit("Pad");
        desk.pass(0ms);
        CHECK(fs::is_empty(dir.root));
        desk.pass(2min);
        CHECK_FALSE(fs::is_empty(dir.root));
    }
    SECTION("Undo back to the saved project") {
        desk.state.history(false);
        desk.pass(0ms);
        CHECK(fs::is_empty(dir.root));
    }
    SECTION("Another project after Discard") {
        desk.state.replace(named("Next"));
        desk.pass(0ms);
        CHECK(fs::is_empty(dir.root));
    }
    SECTION("Closing without saving") {
        desk.saver.close();
        CHECK(fs::is_empty(dir.root));
    }
    SECTION("Restoring a checkpoint keeps the copies of the open project") {
        desk.state.restore_version(named("Older"));
        desk.pass(0ms);
        CHECK_FALSE(fs::is_empty(dir.root));
    }
    CHECK_FALSE(desk.saver.take_error());
}

TEST_CASE("Recovered work returns to its file as unsaved changes", "[persistence][autosave]") {
    Folder dir;
    const auto file = dir.path / fs::path(u8"Citt\u00e0.kj");
    {
        Desk desk(dir.root);
        desk.state.save(file);
        desk.edit("Lead");
        desk.saver.protect(desk.state, desk.now); // Before a risky step, without waiting for the interval.
        desk.settle();
    }
    const auto saved = bytes(file);
    auto found = list_autosaves(dir.root);
    REQUIRE(found.size() == 1);
    CHECK(found[0].source == AutosaveSource{"Citt\xc3\xa0", file, true});
    CHECK_FALSE(found[0].project_changed);

    Desk desk(dir.root);
    auto session = AutosaveSession::open(dir.root, found[0].id);
    auto recovered = session.load();
    auto owner = std::make_shared<ProjectStorage>(file);
    desk.state.replace(*owner->open().saved, owner->path(), owner);
    desk.state.restore_version(std::move(recovered.project));
    desk.saver.adopt(std::move(session), desk.state);
    CHECK(desk.state.dirty());
    CHECK(desk.state.path == owner->path());
    desk.pass(10min);
    CHECK(copies(dir.root / found[0].id).size() == 1); // It is still protected, and nothing new was written.
    CHECK(bytes(file) == saved);
    desk.state.save(file);
    desk.pass(0ms);
    CHECK(fs::is_empty(dir.root));
    CHECK(load_project(file).tracks.size() == 1);
}

TEST_CASE("Running instances keep their copies to themselves", "[persistence][autosave]") {
    Folder dir;
    auto first = AutosaveSession::create(dir.root), second = AutosaveSession::create(dir.root);
    first.write(named("One"), {"One", {}});
    second.write(named("Two"), {"Two", {}});
    CHECK(list_autosaves(dir.root).empty());
    prune_autosaves(dir.root);
    CHECK_THROWS_AS(AutosaveSession::open(dir.root, first.id()), Error);
    { const auto ended = std::move(first); }
    const auto found = list_autosaves(dir.root);
    REQUIRE(found.size() == 1);
    CHECK(found[0].source.name == "One");
    CHECK(copies(dir.root / second.id()).size() == 1);
}

TEST_CASE("A damaged or unfinished copy leaves the earlier one usable", "[persistence][autosave]") {
    Folder dir;
    std::string id;
    {
        auto session = AutosaveSession::create(dir.root);
        id = session.id();
        for (const auto* name : {"One", "Two", "Three", "Four"}) session.write(named(name), {name, {}});
    }
    auto files = copies(dir.root / id);
    REQUIRE(files.size() == kept_autosave_copies);
    const auto newest = bytes(files.back());
    std::ofstream(files.back(), std::ios::binary | std::ios::trunc) << newest.substr(0, newest.size() / 2);
    std::ofstream(dir.root / id / "staged.tmp") << "half";
    const auto found = list_autosaves(dir.root);
    REQUIRE(found.size() == 1);
    CHECK(found[0].source.name == "Three");
    auto session = AutosaveSession::open(dir.root, id);
    CHECK(session.load().project.name == "Three");
    session.write(named("Five"), {"Five", {}});
    CHECK(session.load().project.name == "Five");
}

TEST_CASE("Audio is written once and only when the project does not store it", "[persistence][autosave][assets]") {
    Folder dir;
    const auto file = dir.path / "song.kj";
    Session source(named("Song"), empty_device_catalog, application_media_services());
    source.commit(0, std::vector<Command>{AdmitAudioAsset{"Stored", tone(0.25f)}});
    save_project(file, *source.snapshot().project);
    source.commit(1, std::vector<Command>{AdmitAudioAsset{"New", tone(0.5f)}});
    const auto project = source.snapshot().project;
    std::string id;
    {
        auto session = AutosaveSession::create(dir.root);
        id = session.id();
        session.write(*project, {"song", file});
        const auto audio = dir.root / id / "assets";
        REQUIRE(std::distance(fs::directory_iterator(audio), {}) == 1);
        const auto object = audio / project->assets[1].metadata.digest;
        const auto written = fs::last_write_time(object);
        session.write(*project, {"song", file});
        CHECK(fs::last_write_time(object) == written);
    }
    const auto recovered = AutosaveSession::open(dir.root, id).load();
    CHECK(recovered.project == *project);
    CHECK(std::ranges::all_of(recovered.project.assets, [](const auto& asset) { return asset.content != nullptr; }));

    const auto target = dir.path / "recovered.kj";
    copy_autosave(dir.root, id, target);
    CHECK(load_project(target).assets[1].availability() == AssetAvailability::available);
    CHECK_THROWS_AS(copy_autosave(dir.root, id, target), Error); // Never over a project.

    std::ofstream(file, std::ios::app) << "\n";
    CHECK(list_autosaves(dir.root).at(0).project_changed);
}

TEST_CASE("A failure is reported once, keeps the last copy and is retried", "[persistence][autosave]") {
    Folder dir;
    std::ofstream(dir.root) << "not a folder";
    Desk desk(dir.root);
    desk.edit("Bass");
    desk.pass(0ms);
    desk.pass(2min);
    CHECK(desk.saver.take_error());
    desk.pass(2min);
    CHECK_FALSE(desk.saver.take_error());
    CHECK(desk.state.view.project->tracks.size() == 1);
    fs::remove(dir.root);
    desk.pass(2min);
    CHECK_FALSE(desk.saver.take_error());
    REQUIRE(std::distance(fs::directory_iterator(dir.root), {}) == 1);
    const auto folder = fs::directory_iterator(dir.root)->path();
#ifdef _WIN32 // The lock keeps the folder itself, so only the copies can go.
    for (const auto& copy : copies(folder)) fs::remove(copy);
#else
    fs::remove_all(dir.root); // Someone emptied the folder.
#endif
    CHECK((!fs::exists(folder) || copies(folder).empty()));
    desk.edit("Lead");
    desk.pass(0ms);
    desk.pass(2min);
    CHECK_FALSE(desk.saver.take_error());
    REQUIRE(std::distance(fs::directory_iterator(dir.root), {}) == 1);
    CHECK(copies(fs::directory_iterator(dir.root)->path()).size() == 1);
}

TEST_CASE("Autosave off writes nothing, and a stopped copy is abandoned", "[persistence][autosave]") {
    Folder dir;
    Desk desk(dir.root, 0ms);
    desk.edit("Bass");
    desk.pass(0ms);
    desk.pass(60min);
    desk.saver.protect(desk.state, desk.now);
    CHECK_FALSE(fs::exists(dir.root));
    auto session = AutosaveSession::create(dir.root);
    session.write(named("One"), {"One", {}});
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(session.write(named("Two"), {"Two", {}}, stop.get_token()), Error);
    CHECK(session.load().project.name == "One");
}

TEST_CASE("Old unsaved work is limited and the newest stays", "[persistence][autosave]") {
    Folder dir;
    std::string last;
    for (std::size_t i = 0; i < kept_autosaved_documents + 2; ++i) {
        auto session = AutosaveSession::create(dir.root);
        session.write(named("Song"), {"Song " + std::to_string(i), {}});
        fs::last_write_time(copies(dir.root / session.id()).front(), fs::file_time_type::clock::now() - std::chrono::minutes(60 - static_cast<int>(i)));
        last = session.id();
    }
    fs::create_directory(dir.root / "notes"); // Not a folder of KJ.
    prune_autosaves(dir.root);
    const auto found = list_autosaves(dir.root);
    CHECK(found.size() == kept_autosaved_documents);
    CHECK(std::ranges::any_of(found, [&](const auto& copy) { return copy.id == last; }));
    CHECK(std::ranges::none_of(found, [](const auto& copy) { return copy.source.name == "Song 0" || copy.source.name == "Song 1"; }));
    CHECK(fs::exists(dir.root / "notes"));
    CHECK_THROWS_AS(AutosaveSession::open(dir.root, "../notes"), Error);
}
