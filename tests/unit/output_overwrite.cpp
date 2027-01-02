#include <kj/persistence.hpp>
#include <kj/project_file.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <fstream>
#include <functional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace kj;
namespace fs = std::filesystem;

namespace {

struct Folder {
    Folder() : path(fs::temp_directory_path() / ("kj-overwrite-" + std::to_string(std::random_device{}()))) {
        fs::create_directories(path);
        path = fs::canonical(path);
    }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
    fs::path path;
};

std::string bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}

Project named(const std::string& name) { return {name, 120'000, 1, {}}; }

ErrorCode failure_code(const std::function<void()>& action) {
    try {
        action();
    } catch (const Error& error) {
        return error.code;
    }
    FAIL("Expected a KJ error");
    return ErrorCode::io;
}

} // namespace

TEST_CASE("Refusing an existing project keeps its bytes and reports conflict", "[unit][persistence][overwrite]") {
    const Folder folder;
    const auto path = folder.path / "Song.kj";
    save_project(path, named("First"));
    const auto before = bytes(path);

    CHECK(failure_code([&] {
        save_project(path, named("Second"), ProjectSaveMode::refuse_existing);
    }) == ErrorCode::conflict);
    CHECK(bytes(path) == before);
    CHECK(load_project(path).name == "First");

    CHECK(failure_code([&] {
        ProjectStorage storage(path);
        storage.save(named("Third"), ProjectStorage::OlderFile::refuse, ProjectStorage::ExistingFile::refuse);
    }) == ErrorCode::conflict);
    CHECK(bytes(path) == before);
    CHECK(load_project(path).name == "First");

    save_project(path, named("Second"), ProjectSaveMode::replace_existing);
    CHECK(load_project(path).name == "Second");
    CHECK(bytes(path) != before);
}

TEST_CASE("Older project formats are still refused when replacing", "[unit][persistence][overwrite]") {
    const Folder folder;
    const auto path = folder.path / "Older.kj";
    fs::copy_file(fs::path(KJ_TEST_FIXTURES) / "lantern-crossing-v23.kj", path);
    const auto before = bytes(path);

    CHECK(failure_code([&] {
        save_project(path, named("Replacement"), ProjectSaveMode::refuse_existing);
    }) == ErrorCode::conflict);
    CHECK(bytes(path) == before);

    CHECK(failure_code([&] {
        save_project(path, named("Replacement"), ProjectSaveMode::replace_existing);
    }) == ErrorCode::version);
    CHECK(bytes(path) == before);
    CHECK_FALSE(fs::exists(folder.path / "Older.kj.format-23.bak"));
}

TEST_CASE("Publication refuses a target that appeared after staging", "[unit][persistence][overwrite]") {
    const Folder folder;
    const auto staged = folder.path / "staged.tmp";
    const auto target = folder.path / "Target.kj";
    std::ofstream(staged, std::ios::binary) << "new bytes";
    std::ofstream(target, std::ios::binary) << "old bytes";

    CHECK(failure_code([&] { publish_project_file(staged, target, false); }) == ErrorCode::conflict);
    CHECK(bytes(target) == "old bytes");
    CHECK(bytes(staged) == "new bytes");

    fs::remove(target);
    publish_project_file(staged, target, false);
    CHECK(bytes(target) == "new bytes");
    CHECK_FALSE(fs::exists(staged));

    const auto newer = folder.path / "newer.tmp";
    std::ofstream(newer, std::ios::binary) << "newer bytes";
    publish_project_file(newer, target, true);
    CHECK(bytes(target) == "newer bytes");
    CHECK_FALSE(fs::exists(newer));
}

TEST_CASE("A project opened before its target appears refuses the new file", "[unit][persistence][overwrite]") {
    const Folder folder;
    const auto path = folder.path / "Late.kj";
    ProjectStorage storage(path);
    std::ostringstream document;
    write_project(document, named("Appeared"));
    const auto appeared = document.str();
    std::ofstream(path, std::ios::binary) << appeared;

    CHECK(failure_code([&] {
        storage.save(named("Second"), ProjectStorage::OlderFile::refuse, ProjectStorage::ExistingFile::refuse);
    }) == ErrorCode::conflict);
    CHECK(bytes(path) == appeared);
}

TEST_CASE("Concurrent first saves publish exactly one complete project", "[unit][persistence][overwrite]") {
    const Folder folder;
    const auto path = folder.path / "Race.kj";
    constexpr int writers = 4;
    std::atomic<int> ready{};
    std::atomic<bool> start{};
    std::atomic<int> winners{}, conflicts{}, other{};
    std::vector<std::thread> threads;
    for (int index = 0; index < writers; ++index) {
        threads.emplace_back([&, index] {
            ready.fetch_add(1);
            while (!start.load()) std::this_thread::yield();
            try {
                save_project(path, named("Racer " + std::to_string(index)), ProjectSaveMode::refuse_existing);
                winners.fetch_add(1);
            } catch (const Error& error) {
                if (error.code == ErrorCode::conflict) conflicts.fetch_add(1);
                else other.fetch_add(1);
            }
        });
    }
    while (ready.load() != writers) std::this_thread::yield();
    start.store(true);
    for (auto& thread : threads) thread.join();

    CHECK(winners.load() == 1);
    CHECK(conflicts.load() == writers - 1);
    CHECK(other.load() == 0);
    const auto saved = load_project(path);
    CHECK(saved.name.starts_with("Racer "));
    auto recovery = fs::path(path);
    recovery += ".kj-recovery";
    for (const auto* leftover : {"intent", "ready", "record.tmp", "candidate"})
        CHECK_FALSE(fs::exists(recovery / leftover));
}
