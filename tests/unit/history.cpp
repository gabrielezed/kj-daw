// HISTORY-001 checkpoints and variants in the project's sibling history directory.
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
#include <random>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

// Mono PCM16 at 8 kHz holding one level.
std::shared_ptr<const AudioAssetContent> constant(std::uint32_t frames, std::int16_t level) {
    const auto path = fs::current_path() / ("history-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R','I','F','F'};
    const auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
    const auto u16 = [&](std::uint16_t v) { bytes.push_back(static_cast<std::uint8_t>(v)); bytes.push_back(static_cast<std::uint8_t>(v >> 8)); };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n) u16(static_cast<std::uint16_t>(level));
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    fs::remove(path, ignored);
    return content;
}

DeviceCatalog empty() { return DeviceCatalog{std::span<const InstrumentProvider* const>{}, {}}; }

std::string text(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}

struct Folder {
    fs::path path = fs::temp_directory_path() / ("kj-history-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directories(path); }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

Project with_track(const Project& base, const std::string& name) {
    const auto catalog = empty();
    Session session(base, catalog);
    return *session.commit(0, std::array<Command, 1>{AddTrack{name}}).state.project;
}

TEST_CASE("Checkpoints form variants that survive reopening", "[unit][history]") {
    Folder folder;
    const auto file = folder.path / "Song.kj";
    const Project first{"Song", 120'000, 1, {}};
    const auto second = with_track(first, "Drums");
    const auto third = with_track(second, "Bass");
    std::string a, b, c;
    {
        ProjectStorage storage(file);
        storage.save(first);
        CHECK(storage.versions().checkpoints.empty());
        const auto one = storage.checkpoint(first, "Sketch", "Zed");
        a = one.id;
        CHECK(a.size() == 64);
        CHECK(one.parents.empty());
        // An unchanged project does not add a checkpoint.
        CHECK(storage.checkpoint(first, "Again", "Zed").id == a);
        const auto two = storage.checkpoint(second, "Drums in", "agent");
        b = two.id;
        CHECK(two.parents == std::vector{a});
        auto history = storage.versions();
        REQUIRE(history.checkpoints.size() == 2);
        CHECK(history.current == "Main");
        CHECK(history.variants == std::vector<Variant>{{"Main", b}});
        CHECK(text(storage.open_version(a)) == text(first));
        CHECK(text(storage.open_version(b)) == text(second));

        // A variant from the first checkpoint grows independently.
        storage.create_variant("Minimal", a);
        c = storage.checkpoint(third, "Bass only", "Zed").id;
        history = storage.versions();
        CHECK(history.current == "Minimal");
        CHECK(std::ranges::find(history.checkpoints, c, &Checkpoint::id)->parents == std::vector{a});
        CHECK_THROWS_AS(storage.create_variant("Minimal", {}), Error);
        CHECK_THROWS_AS(storage.create_variant("Bad\nName", {}), Error);
        CHECK_THROWS_AS(storage.create_variant("Ghost", std::string(64, 'a')), Error);
        CHECK_THROWS_AS(storage.remove_variant("Minimal"), Error);
        storage.select_variant("Main");
        storage.rename_variant("Minimal", "Sparse");
    }
    ProjectStorage reopened(file);
    const auto history = reopened.versions();
    CHECK(history.checkpoints.size() == 3);
    CHECK(history.current == "Main");
    CHECK(history.variants == std::vector<Variant>{{"Main", b}, {"Sparse", c}});
    CHECK(text(reopened.open_version(c)) == text(third));
    reopened.remove_variant("Sparse");
    CHECK(reopened.versions().variants.size() == 1);
    CHECK(reopened.versions().checkpoints.size() == 3);
}

TEST_CASE("Checkpoints keep unsaved audio restorable", "[unit][history]") {
    Folder folder;
    const auto file = folder.path / "Audio.kj";
    const auto catalog = empty();
    Session session(Project{"Audio", 120'000, 1, {}}, catalog);
    const auto project = *session.commit(0, std::array<Command, 1>{AdmitAudioAsset{"Hold", constant(800, 1000)}}).state.project;
    ProjectStorage storage(file);
    storage.save(Project{"Audio", 120'000, 1, {}});
    const auto id = storage.checkpoint(project, "With audio", "Zed").id;
    const auto restored = storage.open_version(id);
    REQUIRE(restored.assets.size() == 1);
    CHECK(restored.assets[0].content);
    CHECK(restored.assets[0].metadata == project.assets[0].metadata);
}

TEST_CASE("Damaged history is reported and preserved", "[unit][history]") {
    Folder folder;
    const auto file = folder.path / "Damage.kj";
    ProjectStorage storage(file);
    storage.save(Project{"Damage", 120'000, 1, {}});
    const auto id = storage.checkpoint(Project{"Damage", 120'000, 1, {}}, "One", "Zed").id;
    CHECK_THROWS_AS(storage.checkpoint(Project{"Damage", 120'000, 1, {}}, "", "Zed"), Error);
    // The last byte belongs to the record of the newest checkpoint, which is the head.
    const auto pack = folder.path / "Damage.kj.kj-history" / "music.pack";
    const auto size = fs::file_size(pack);
    {
        std::fstream damage(pack, std::ios::in | std::ios::out | std::ios::binary);
        damage.seekg(-1, std::ios::end);
        const auto last = static_cast<char>(damage.get());
        damage.seekp(-1, std::ios::end);
        damage.put(static_cast<char>(last ^ 1));
    }
    fs::last_write_time(pack, fs::last_write_time(pack) + std::chrono::seconds(2));
    CHECK_THROWS_AS(storage.versions(), Error);
    CHECK_THROWS_AS(storage.checkpoint(with_track({"Damage", 120'000, 1, {}}, "More"), "Two", "Zed"), Error);
    CHECK(fs::file_size(pack) == size);
    CHECK_THROWS_AS(storage.open_version(id), Error);
}

TEST_CASE("One damaged version leaves the others usable", "[unit][history]") {
    Folder folder;
    const auto file = folder.path / "Damage.kj";
    std::vector<std::string> ids;
    std::uintmax_t second{};
    const auto pack = folder.path / "Damage.kj.kj-history" / "music.pack";
    std::vector<Project> music{Project{"Damage", 120'000, 1, {}}};
    for (const auto* name : {"One", "Two", "Three"}) music.push_back(with_track(music.back(), name));
    {
        ProjectStorage storage(file);
        storage.save(music[0]);
        for (std::size_t i = 0; i < 4; ++i) {
            if (i == 1) second = fs::file_size(pack);
            ids.push_back(storage.checkpoint(music[i], "Version", "Zed").id);
        }
    }
    {
        std::fstream damage(pack, std::ios::in | std::ios::out | std::ios::binary);
        damage.seekp(static_cast<std::streamoff>(second) + 104 + 20);
        damage.put('\x7f');
    }
    ProjectStorage storage(file);
    CHECK(storage.versions().checkpoints.size() == 4);
    CHECK(text(storage.open_version(ids[0])) == text(music[0]));
    CHECK_THROWS_AS(storage.open_version(ids[1]), Error);
    // The same music again brings the lost version back.
    storage.create_variant("Again", ids[0]);
    (void)storage.checkpoint(music[1], "Repaired", "Zed");
    for (std::size_t i = 0; i < 4; ++i) CHECK(text(storage.open_version(ids[i])) == text(music[i]));
}

TEST_CASE("A history of separate files becomes one compact file", "[unit][history]") {
    Folder folder;
    const auto file = folder.path / "study.kj";
    fs::copy(fs::path(KJ_FIXTURES_DIR) / "history-v1", folder.path, fs::copy_options::recursive);
    const auto files = folder.path / "study.kj.kj-history";
    const auto everything = [](const ProjectStorage& storage) {
        std::string all;
        for (const auto& checkpoint : storage.versions().checkpoints)
            all += checkpoint.id + checkpoint.name + text(storage.open_version(checkpoint.id));
        return all;
    };
    ProjectStorage storage(file);
    const auto before = storage.versions();
    const auto music = everything(storage);
    CHECK(before.checkpoints.size() == 4);
    CHECK(before.current == "Main");
    const auto undo = storage.load_undo();
    REQUIRE(undo);
    CHECK(undo->undo.size() == 3);
    CHECK(undo->redo.size() == 1);
    CHECK_FALSE(fs::exists(files / "music.pack")); // Reading changes nothing.

    storage.select_variant("Quiet");
    CHECK(fs::exists(files / "music.pack"));
    CHECK(everything(storage) == music);
    CHECK(storage.versions().variants == before.variants);
    CHECK(storage.versions().current == "Quiet");
    REQUIRE(storage.load_undo()); // Still in separate files until the next save.
    CHECK(fs::exists(files / "objects"));
    storage.save_undo(*undo);
    CHECK_FALSE(fs::exists(files / "objects"));
    CHECK_FALSE(fs::exists(files / "checkpoints"));
    CHECK(fs::exists(files / "before-conversion" / "checkpoints"));
    CHECK(everything(storage) == music);
    const auto again = storage.load_undo();
    REQUIRE(again);
    REQUIRE(again->undo.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) CHECK(text(*again->undo[i]) == text(*undo->undo[i]));
    CHECK(text(*again->redo[0]) == text(*undo->redo[0]));
}

TEST_CASE("Undo history survives reopening the saved project", "[unit][history]") {
    Folder folder;
    const auto file = folder.path / "Undo.kj";
    const auto catalog = empty();
    Session session(Project{"Undo", 120'000, 1, {}}, catalog);
    auto state = session.commit(0, std::array<Command, 1>{AddTrack{"One"}}).state;
    state = session.commit(state.revision, std::array<Command, 1>{AddTrack{"Two"}}).state;
    state = session.undo(state.revision);
    const auto expected_undo = text(*session.history().undo.back());
    {
        ProjectStorage storage(file);
        storage.save(*state.project);
        const auto history = session.history();
        storage.save_undo({history.undo, history.redo});
    }
    ProjectStorage storage(file);
    const auto opened = storage.open();
    const auto entries = storage.load_undo();
    REQUIRE(entries);
    CHECK(entries->undo.size() == 1);
    CHECK(entries->redo.size() == 1);
    Session reopened(*opened.saved, catalog);
    reopened.restore_history({entries->undo, entries->redo});
    auto now = reopened.redo(0);
    CHECK(now.project->tracks.size() == 2);
    now = reopened.undo(now.revision);
    now = reopened.undo(now.revision);
    CHECK(now.project->tracks.empty());
    CHECK(text(*session.history().undo.back()) == expected_undo);

    // Saving a different document without entries detaches the stored ones.
    storage.save(with_track(*opened.saved, "Three"));
    CHECK_FALSE(storage.load_undo());
}

} // namespace
