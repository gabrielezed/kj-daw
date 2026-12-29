// HISTORY-005: every step of a history write, as a crash would leave the files there, and as a failure at that point (ADR-119).
#include <kj/persistence.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <functional>
#include <map>
#include <random>
#include <sstream>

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
    for (const auto& checkpoint : history.checkpoints) found[checkpoint.id] = text(storage.open_version(checkpoint.id));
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
        else for (const auto& [id, value] : same) // No checkpoint without its variant.
            REQUIRE((before.contains(id) || (before.empty() && value == " current")));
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
} // namespace
