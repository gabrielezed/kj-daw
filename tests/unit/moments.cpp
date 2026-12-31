// VARIANT-003 (ADR-138): the moments that KJ keeps by itself, and which of them age thins out.
#include "core/WorkspaceState.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <random>

using namespace kj;
using kj::ui::WorkspaceState;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
struct Folder {
    fs::path path = fs::temp_directory_path() / ("kj-moments-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directories(path); path = fs::canonical(path); }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

struct Desk {
    void add(const char* track) { state.commit({AddTrack{track}}); }
    VersionHistory history() const { return state.writer()->versions(); }
    std::string head() const {
        const auto all = history();
        return std::ranges::find(all.variants, all.current, &Variant::name)->head;
    }
    // Oldest first, as `why:name`.
    std::vector<std::string> kept() const {
        std::vector<std::string> list;
        for (const auto& each : history().checkpoints) list.push_back(std::string(moment_name(each.moment)) + ":" + each.name);
        return list;
    }
    // KJ closes and opens the file again.
    void reopen() {
        const auto path = state.path;
        state.replace(Project{"Empty", 120'000, 1, {}});
        auto owner = std::make_shared<ProjectStorage>(path);
        state.replace(*owner->open().saved, owner->path(), owner);
    }
    Folder folder;
    WorkspaceState state;
    fs::path file = folder.path / "Song.kj";
};
using List = std::vector<std::string>;

constexpr std::int64_t hour = 3'600'000, day = 24 * hour;
Checkpoint moment(std::string id, std::int64_t created, std::string parent = {}, Moment why = Moment::interval) {
    return {id, parent.empty() ? List{} : List{parent}, "music " + id, id, "KJ", created, why};
}
List names(const std::vector<Checkpoint>& list) {
    List result;
    for (const auto& each : list) result.push_back(each.name);
    return result;
}
} // namespace

TEST_CASE("A save keeps a moment, and equal music keeps none", "[unit][history]") {
    Desk desk;
    desk.state.keep_moment(Moment::change_music, "Nowhere"); // Without a file there is nowhere to keep it.
    desk.add("Drums");
    desk.state.save(desk.file);
    CHECK(desk.kept() == List{"save:Saved"});
    desk.state.save(desk.file);
    desk.add("Bass");
    desk.state.history(false);
    desk.state.save(desk.file);
    CHECK(desk.kept().size() == 1);
    desk.add("Guitar");
    desk.state.save(desk.file);
    CHECK(desk.kept() == List{"save:Saved", "save:Saved"});

    // A name goes on the music that KJ kept by itself, once.
    const auto epoch = desk.state.history_epoch;
    const auto named = desk.state.name_moment("Good one", "desktop").id;
    CHECK(desk.head() == named);
    CHECK(desk.state.name_moment("Again", "desktop").id == named);
    desk.state.keep_moment(Moment::change_music, "Before");
    CHECK(desk.kept() == List{"save:Saved", "save:Saved", ":Good one"});
    CHECK(names(moments_of(desk.history(), "Main")) == List{"Good one", "Saved"});
    CHECK(desk.state.history_epoch == epoch); // Whoever names it tells the others.
    desk.reopen();
    CHECK(desk.kept() == List{"save:Saved", "save:Saved", ":Good one"});
}

TEST_CASE("The music of an opened file is kept before a change replaces it", "[unit][history]") {
    Desk desk;
    desk.add("Drums");
    { ProjectStorage(desk.file).save(*desk.state.view.project); } // As an earlier KJ did, without a history.
    auto owner = std::make_shared<ProjectStorage>(desk.file);
    desk.state.replace(*owner->open().saved, owner->path(), owner);
    owner.reset();
    CHECK(desk.history().checkpoints.empty());
    desk.add("Bass");
    desk.state.save(desk.file);
    CHECK(desk.kept() == List{"opened:As opened", "save:Saved"});
    CHECK(desk.state.writer()->open_version(desk.history().checkpoints[0].id).tracks.size() == 1);
    desk.reopen();
    desk.add("Keys");
    desk.state.keep_moment(Moment::close, "Closed without saving");
    CHECK(desk.kept() == List{"opened:As opened", "save:Saved", "close:Closed without saving"});
}

TEST_CASE("Work without a save is kept after ten minutes", "[unit][history]") {
    Desk desk;
    desk.add("Drums");
    desk.state.save(desk.file);
    const auto start = std::chrono::steady_clock::time_point{} + 1h;
    desk.state.tick_moment(start, true);
    desk.state.tick_moment(start + 1h, true);
    CHECK(desk.kept().size() == 1); // Nothing changed.
    desk.add("Bass");
    desk.state.tick_moment(start + 1h, true);
    desk.state.tick_moment(start + 1h + 9min, true);
    CHECK(desk.kept().size() == 1);
    desk.state.tick_moment(start + 1h + 11min, false); // A take is running.
    CHECK(desk.kept().size() == 1);
    desk.state.tick_moment(start + 1h + 12min, true);
    CHECK(desk.kept() == List{"save:Saved", "interval:While working"});
    desk.state.tick_moment(start + 3h, true);
    CHECK(desk.kept().size() == 2);
    CHECK(desk.state.dirty()); // The file is still the one that was saved.
}

TEST_CASE("Work on an older version leaves the present of the variant alone", "[unit][history]") {
    Desk desk;
    desk.add("Drums");
    desk.state.save(desk.file);
    const auto old = desk.head();
    desk.add("Bass");
    desk.state.keep_moment(Moment::change_music, "Before going back");
    const auto present = desk.head();
    desk.state.switch_music(desk.state.writer()->open_version(old), {"Main", {}, old}, "Open Version");
    desk.state.keep_moment(Moment::interval, "While working");
    CHECK(desk.state.version_base == old); // The same music.
    desk.add("Keys");
    desk.state.save(desk.file);
    desk.add("Pad");
    desk.state.keep_moment(Moment::interval, "While working");
    CHECK(desk.head() == present);
    const auto last = desk.state.version_base;
    CHECK(desk.state.writer()->holds(last, *desk.state.view.project));
    // The variant shows the end of the line that left it, and a new variant goes on from there.
    CHECK(names(moments_of(desk.history(), "Main")) == List{"While working", "Before going back", "Saved"});
    desk.state.writer()->create_variant("Other", desk.state.version_base);
    CHECK(desk.head() == last);
    CHECK(names(moments_of(desk.history(), "Main")) == List{"Before going back", "Saved"});
    CHECK(names(moments_of(desk.history(), "Other")) == List{"While working", "Saved", "Saved"});
}

TEST_CASE("A moment that cannot be kept never stops the save", "[unit][history]") {
    Desk desk;
    desk.add("Drums");
    desk.state.save(desk.file);
    const auto blocked = desk.folder.path / "Song.kj.kj-history" / "record.tmp";
    fs::create_directory(blocked);
    desk.add("Bass");
    CHECK_NOTHROW(desk.state.save(desk.file));
    CHECK_FALSE(desk.state.dirty());
    CHECK(desk.state.take_moment_error());
    desk.add("Keys");
    desk.state.save(desk.file);
    CHECK_FALSE(desk.state.take_moment_error()); // Told once.
    CHECK_THROWS_AS(desk.state.keep_moment(Moment::change_music, "Before"), Error);
    fs::remove(blocked);
    desk.state.save(desk.file);
    CHECK(desk.kept().size() == 2);
    CHECK(desk.state.view.project->tracks.size() == 3);
}

TEST_CASE("Age thins out moments and spares names, heads and ends of lines", "[unit][history]") {
    const auto now = 40 * day + 10 * hour;
    const auto week = now - 3 * day, old = 20 * day; // One an hour, one a day.
    const std::vector<Checkpoint> list{
        moment("a", old + 1), moment("b", old + 2 * hour, "a"), moment("name", old + 3 * hour, "b", Moment::none),
        moment("c", old + 4 * hour, "name"), moment("d", old + day, "c"),
        moment("side", old + 5 * hour, "b"),                                     // The end of a line of its own.
        moment("e", week + 1, "d"), moment("f", week + 2, "e"), moment("g", week + hour, "f"),
        moment("h", now - 2000, "g"), moment("i", now - 1000, "h"),
    };
    const std::vector<Variant> variants{{"Main", "i"}};
    CHECK(thinned_moments(list, variants, now) == std::set<std::string>{"a", "b", "e"});
    // A head stays, also when the line goes on in another variant.
    CHECK(thinned_moments(list, std::vector<Variant>{{"Main", "i"}, {"Other", "e"}}, now) == std::set<std::string>{"a", "b"});
    // A clock that is behind thins nothing.
    CHECK(thinned_moments(list, variants, 0).empty());
    // What stays now is what stays when the hours have become days.
    const auto later = thinned_moments(list, variants, now + 30 * day);
    CHECK(later == std::set<std::string>{"a", "b", "e", "f", "h"});
}
