// HISTORY-005: every step of a history write, as a crash would leave the files there, and as a failure at that point (ADR-119).
#include "../../modules/persistence/history_store.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <random>
#include <sstream>
#include <thread>

namespace {
std::function<void(std::string_view)> at_step;
}
namespace kj {
void storage_checkpoint(std::string_view name) { if (at_step) at_step(name); }
}

namespace {
using namespace kj;
namespace fs = std::filesystem;

struct Folder {
    fs::path path = fs::temp_directory_path() / ("kj-history-faults-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directories(path); }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

constexpr auto name = "study.kj", history_name = "study.kj.kj-history";
const fs::path fixture = fs::path(KJ_FIXTURES_DIR) / "history-v1";

std::string text(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}
Project study(int number) {
    auto project = load_project(fixture / name);
    project.name = "Study " + std::to_string(number);
    return project;
}
// The project and its history, without the writer lock of the running owner.
void copy_project(const fs::path& from, const fs::path& to) {
    fs::create_directories(to);
    fs::copy_file(from / name, to / name);
    if (fs::exists(from / history_name)) fs::copy(from / history_name, to / history_name, fs::copy_options::recursive);
}

// What can be read back: each checkpoint with its document, then the variants.
std::map<std::string, std::string> music(const ProjectStorage& storage) {
    std::map<std::string, std::string> found;
    const auto history = storage.versions();
    for (const auto& checkpoint : history.checkpoints)
        if (!history.thinned.contains(checkpoint.id)) found[checkpoint.id] = text(storage.open_version(checkpoint.id));
    for (const auto& variant : history.variants)
        found["variant " + variant.name] = variant.head + (variant.name == history.current ? " current" : "");
    return found;
}
std::vector<std::string> steps(const ProjectStorage& storage) {
    std::vector<std::string> found;
    if (const auto entries = storage.load_undo()) {
        for (const auto& entry : entries->undo) found.push_back("undo " + text(*entry));
        for (const auto& entry : entries->redo) found.push_back("redo " + text(*entry));
    }
    return found;
}

using Action = std::function<void(ProjectStorage&)>;

// Runs the action on a copy of the project, looks at the files after each step, then lets each step fail.
void survive(const fs::path& start, const Action& action, std::size_t least_steps) {
    Folder folder;
    std::map<std::string, std::string> before, after;
    std::vector<std::string> undo_before, undo_after;
    copy_project(start, folder.path / "work");
    std::vector<std::string> names;
    std::vector<std::uintmax_t> sizes;
    const auto pack_size = [](const fs::path& at) {
        const auto pack = at / history_name / "music.pack";
        return fs::exists(pack) ? fs::file_size(pack) : 0;
    };
    {
        ProjectStorage storage(folder.path / "work" / name);
        before = music(storage);
        undo_before = steps(storage);
        const auto first = pack_size(folder.path / "work");
        at_step = [&](std::string_view step) {
            const auto copy = folder.path / ("step-" + std::to_string(names.size()));
            copy_project(folder.path / "work", copy);
            names.emplace_back(step);
            sizes.push_back(pack_size(copy));
        };
        action(storage);
        at_step = {};
        after = music(storage);
        undo_after = steps(storage);
        // An append that was cut in the middle.
        auto last = first;
        for (std::size_t i = 0, count = names.size(); i < count; ++i) {
            if (sizes[i] > last + 60 && last) {
                const auto copy = folder.path / ("step-" + std::to_string(names.size()));
                copy_project(folder.path / ("step-" + std::to_string(i)), copy);
                fs::resize_file(copy / history_name / "music.pack", last + 60);
                // The variants that name what was cut are only written afterwards.
                if (names[i] == "history-before-head" || names[i] == "undo-before-list") names.push_back("torn " + names[i]);
                else fs::remove_all(copy);
            }
            last = sizes[i];
        }
    }
    CHECK(names.size() >= least_steps);
    for (std::size_t i = 0; i < names.size(); ++i) {
        CAPTURE(i, names[i]);
        ProjectStorage storage(folder.path / ("step-" + std::to_string(i)) / name);
        const auto found = music(storage);
        for (const auto& [id, value] : before) if (!id.starts_with("variant ")) REQUIRE(found.at(id) == value);
        for (const auto& [id, value] : found) {
            if (id.starts_with("variant ")) {
                // A first checkpoint begins with an empty variant.
                const bool known = (before.contains(id) && before.at(id) == value) || (after.contains(id) && after.at(id) == value) ||
                                   (before.empty() && value == " current");
                REQUIRE(known);
            } else REQUIRE((after.contains(id) && after.at(id) == value));
        }
        const auto undo = steps(storage);
        REQUIRE((undo == undo_before || undo == undo_after));
        // Work goes on, and everything is still there.
        const auto next = storage.checkpoint(study(99), "After a crash", "Zed").id;
        storage.save_undo({{std::make_shared<const Project>(study(98))}, {}});
        const auto reopened = music(storage);
        REQUIRE(reopened.at(next) == text(study(99)));
        for (const auto& [id, value] : found) if (!id.starts_with("variant ")) REQUIRE(reopened.at(id) == value);
        REQUIRE(steps(storage) == std::vector{"undo " + text(study(98))});
    }
    // A failure of the forgetting itself leaves the action done, so what counts is that nothing is lost.
    for (std::size_t fail = 0; fail < names.size(); ++fail) {
        if (names[fail].starts_with("torn")) break;
        CAPTURE(fail, names[fail]);
        const auto copy = folder.path / ("fail-" + std::to_string(fail));
        copy_project(start, copy);
        ProjectStorage storage(copy / name);
        std::size_t step{};
        at_step = [&](std::string_view) { if (step++ == fail) throw Error(ErrorCode::io, "Injected failure"); };
        bool failed{};
        try { action(storage); }
        catch (const Error& error) {
            failed = true;
            CHECK(error.code == ErrorCode::io);
        }
        at_step = {};
        const auto same = music(storage);
        REQUIRE(same == music(storage));
        if (!failed) REQUIRE(same.size() == after.size());
        else REQUIRE(same == before);
        for (const auto& [id, value] : before) if (!id.starts_with("variant ")) REQUIRE(same.at(id) == value);
        if (failed) action(storage);
        REQUIRE(music(storage).size() == after.size());
        REQUIRE(steps(storage) == undo_after);
    }
}

const Action keep_version = [](ProjectStorage& storage) { (void)storage.checkpoint(study(20), "Bridge", "Zed"); };
const Action keep_undo = [](ProjectStorage& storage) {
    std::vector<std::shared_ptr<const Project>> undo;
    for (int i = 30; i < 36; ++i) undo.push_back(std::make_shared<const Project>(study(i)));
    storage.save_undo({undo, {std::make_shared<const Project>(study(40))}});
};
// A project whose name does not compress and differs each time.
std::shared_ptr<const Project> noise(std::uint32_t seed) {
    std::mt19937 random(seed);
    auto project = study(50);
    const auto model = project.tracks.at(0);
    for (int i = 0; i < 200; ++i) {
        auto track = model;
        track.clips.clear();
        track.id = {project.next_id++};
        track.name.clear();
        for (int n = 0; n < 150; ++n) track.name += static_cast<char>('0' + random() % 75);
        std::ranges::replace(track.name, '\\', 'x');
        project.tracks.push_back(track);
    }
    return std::make_shared<const Project>(std::move(project));
}
// Lists other undo steps and waits until the ones before are forgotten, or the files of a conversion are gone.
const Action forget = [](ProjectStorage& storage) {
    storage.save_undo({{std::make_shared<const Project>(study(60))}, {}});
    const auto observe = std::exchange(at_step, {});
    at_step = [&](std::string_view step) { if (observe && (step.starts_with("forget") || step.starts_with("kept"))) observe(step); };
    auto folder = storage.path();
    folder += ".kj-history";
    const auto start = std::chrono::steady_clock::now();
    while ((fs::file_size(folder / "music.pack") > 1'000'000 || fs::exists(folder / "before-conversion")) &&
           std::chrono::steady_clock::now() - start < std::chrono::seconds(4)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        storage.select_variant(storage.versions().current);
    }
    at_step = observe;
};
const Action new_variant = [](ProjectStorage& storage) { storage.create_variant("Loud", {}); };

TEST_CASE("The first history of a project survives a crash at each step", "[history]") {
    Folder folder;
    ProjectStorage(folder.path / name).save(study(1));
    survive(folder.path, keep_version, 5);
    survive(folder.path, keep_undo, 3);
    survive(folder.path, new_variant, 2);
}

TEST_CASE("A compact history survives a crash at each step", "[history]") {
    Folder folder;
    {
        ProjectStorage storage(folder.path / name);
        storage.save(study(1));
        for (int i = 1; i < 5; ++i) (void)storage.checkpoint(study(i), "Version", "Zed");
        storage.save_undo({{std::make_shared<const Project>(study(8))}, {}});
    }
    survive(folder.path, keep_version, 3);
    survive(folder.path, keep_undo, 3);
    survive(folder.path, new_variant, 2);
}

TEST_CASE("The conversion of an older history survives a crash at each step", "[history]") {
    survive(fixture, keep_version, 8);
    survive(fixture, keep_undo, 8);
    survive(fixture, new_variant, 5);
}

TEST_CASE("Forgetting undo steps survives a crash at each step", "[history]") {
    Folder folder;
    const auto work = folder.path / "work", start = folder.path / "start";
    copy_project(fixture, work);
    { ProjectStorage(work / name).select_variant("Main"); }
    {
        ProjectStorage storage(work / name);
        std::vector<std::shared_ptr<const Project>> undo, redo;
        for (std::uint32_t i = 0; i < 32; ++i) {
            undo.push_back(noise(i));
            redo.push_back(noise(100 + i));
        }
        storage.save_undo({undo, redo});
        copy_project(work, start);
    }
    REQUIRE(fs::file_size(start / history_name / "music.pack") > 1'000'000);
    REQUIRE(fs::exists(start / history_name / "before-conversion"));
    survive(start, forget, 6);
    ProjectStorage storage(start / name);
    forget(storage);
    CHECK(fs::file_size(start / history_name / "music.pack") < 10'000);
    CHECK_FALSE(fs::exists(start / history_name / "before-conversion"));
    CHECK_FALSE(fs::exists(start / history_name / "music.new"));
    CHECK(storage.versions().checkpoints.size() == 4);
    CHECK(steps(storage) == std::vector{"undo " + text(study(60))});
}

TEST_CASE("Thinning old moments survives a crash at each step", "[history]") {
    Folder folder;
    const auto start = folder.path / "start";
    fs::create_directories(start);
    { ProjectStorage(start / name).save(study(1)); }
    // Sixty moments of one hour, three weeks ago, with a name in the middle.
    constexpr std::int64_t hour = 3'600'000;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const auto day = (now / hour / 24 - 21) * hour * 24;
    std::string named;
    {
        HistoryStore files(start / name);
        VersionHistory history{{}, {{"Main", {}}}, "Main", {}};
        for (std::uint32_t i = 0; i < 60; ++i) {
            const auto document = text(*noise(i));
            Checkpoint next{{}, {}, text_digest(document), "While working", "KJ", day + i * 1000, Moment::interval};
            if (i == 20) { next.name = "Good one"; next.moment = Moment::none; }
            if (i) next.parents = {history.variants[0].head};
            next.id = text_digest(checkpoint_record(next));
            if (i == 20) named = next.id;
            history.variants[0].head = next.id;
            history.checkpoints.push_back(next);
            files.add_checkpoint(next.id, document, history);
        }
    }
    REQUIRE(fs::file_size(start / history_name / "music.pack") > 1'000'000);
    survive(start, keep_version, 3);
    survive(start, forget, 3);
    ProjectStorage storage(start / name);
    const auto head = storage.versions().variants[0].head;
    forget(storage);
    CHECK(fs::file_size(start / history_name / "music.pack") < 200'000);
    const auto history = storage.versions();
    CHECK(history.checkpoints.size() == 60); // The records stay, so that the line is whole.
    CHECK(history.thinned.size() == 58);
    const auto shown = moments_of(history, "Main");
    REQUIRE(shown.size() == 2);
    CHECK(shown[0].id == head);
    CHECK(shown[1].id == named);
    CHECK(text(storage.open_version(named)) == text(*noise(20)));
    CHECK_THROWS_AS(storage.open_version(history.checkpoints[0].id), Error);
    CHECK_FALSE(storage.holds(history.checkpoints[0].id, *noise(0)));
    // Music that was given up is stored again when it comes back.
    const auto again = storage.keep_moment(*noise(0), Moment::save, "Saved", "KJ").id;
    CHECK(text(storage.open_version(again)) == text(*noise(0)));
}

TEST_CASE("Files of a conversion stay while a version is only there", "[history]") {
    Folder folder;
    const auto work = folder.path / "work";
    copy_project(fixture, work);
    const auto files = work / history_name;
    std::string damaged;
    {
        ProjectStorage storage(work / name);
        damaged = storage.versions().checkpoints[1].snapshot;
        fs::resize_file(files / "objects" / damaged, 100);
        storage.save_undo({});
    }
    {
        ProjectStorage storage(work / name);
        storage.save_undo({});
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        storage.save_undo({});
    }
    CHECK(fs::file_size(files / "before-conversion" / "objects" / damaged) == 100);
    ProjectStorage storage(work / name);
    const auto history = storage.versions();
    REQUIRE(history.checkpoints.size() == 4);
    for (const auto& checkpoint : history.checkpoints) {
        if (checkpoint.snapshot == damaged) CHECK_THROWS_AS(storage.open_version(checkpoint.id), Error);
        else CHECK_NOTHROW(storage.open_version(checkpoint.id));
    }
}
} // namespace
