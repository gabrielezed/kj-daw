// HISTORY-005: the append-only file of the compact history (ADR-119).
#include "../../modules/persistence/history_pack.hpp"

#include <kj/project.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <random>

using namespace kj;
namespace fs = std::filesystem;
using Kind = HistoryPack::Kind;

namespace {
struct Folder {
    fs::path path = fs::temp_directory_path() / ("kj-pack-" + std::to_string(std::random_device{}()));
    fs::path file = path / "music.pack";
    Folder() { fs::create_directories(path); }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

std::string bytes_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
void write(const fs::path& file, std::string_view bytes) {
    std::ofstream(file, std::ios::binary | std::ios::trunc).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

// A document like a project: many lines, of which an edit changes one.
std::string song(std::uint32_t seed, int edits, int lines = 400) {
    std::mt19937 random(seed);
    std::vector<std::string> notes;
    for (int i = 0; i < lines; ++i) notes.push_back("note " + std::to_string(i) + " " + std::to_string(random() % 100'000) + " 120 " + std::to_string(random() % 128));
    for (int i = 0; i < edits; ++i) notes[random() % notes.size()] = "note edited " + std::to_string(random());
    std::string out;
    for (const auto& note : notes) out += note + "\n";
    return out;
}

std::string add(HistoryPack& pack, Kind kind, std::string_view content, const std::string& base = {}) {
    return pack.add(kind, content, std::span(&base, 1));
}

// Documents 0 to `count` - 1, each based on the one before it.
std::vector<std::string> fill(HistoryPack& pack, int count) {
    std::vector<std::string> ids;
    for (int i = 0; i < count; ++i) ids.push_back(add(pack, Kind::document, song(1, i), ids.empty() ? std::string() : ids.back()));
    return ids;
}

ErrorCode refusal(const auto& action) {
    try { action(); }
    catch (const Error& error) { return error.code; }
    FAIL("Nothing was refused");
    return {};
}
} // namespace

TEST_CASE("A history pack keeps every document as a small difference", "[unit][history]") {
    Folder folder;
    std::vector<std::string> ids;
    {
        HistoryPack pack(folder.file);
        CHECK(pack.entries().empty());
        ids = fill(pack, 120);
        CHECK(pack.read(ids[60]) == song(1, 60)); // Before the commit too.
        CHECK_FALSE(fs::exists(folder.file));
        pack.commit();
        CHECK(pack.bytes() == fs::file_size(folder.file));
        const auto record = add(pack, Kind::checkpoint, "KJ-CHECKPOINT 1\n");
        CHECK(add(pack, Kind::document, song(1, 7)) == ids[7]); // Held already.
        pack.commit();
        ids.push_back(record);
    }
    const HistoryPack pack(folder.file);
    REQUIRE(pack.entries().size() == 121);
    CHECK(pack.damaged() == 0);
    for (int i = 0; i < 120; ++i) REQUIRE(pack.read(ids[static_cast<std::size_t>(i)]) == song(1, i));
    CHECK(pack.read(ids.back()) == "KJ-CHECKPOINT 1\n");
    CHECK(pack.entries()[49].depth == 49);
    CHECK(pack.entries()[50].base.empty()); // Complete again.
    CHECK(pack.entries()[119].depth == 19);
    std::uint64_t complete{};
    for (int i = 0; i < 120; ++i) complete += song(1, i).size();
    CHECK(fs::file_size(folder.file) * 20 < complete);
    CHECK(refusal([&] { (void)pack.read(std::string(64, 'a')); }) == ErrorCode::missing);
}

TEST_CASE("A history pack stores unrelated and unusual documents complete", "[unit][history]") {
    Folder folder;
    HistoryPack pack(folder.file);
    const auto first = add(pack, Kind::document, song(1, 0));
    const auto other = add(pack, Kind::document, song(2, 0), first);
    const auto empty = add(pack, Kind::document, "", first);
    const auto after = add(pack, Kind::document, song(1, 1), empty);
    const auto unknown = add(pack, Kind::document, song(1, 2), std::string(64, 'b'));
    std::mt19937 random(5);
    std::string noise;
    for (int i = 0; i < 300'000; ++i) noise += static_cast<char>(random());
    const auto state = add(pack, Kind::document, noise);
    noise[150'000] = static_cast<char>(noise[150'000] + 1);
    const auto turned = add(pack, Kind::document, noise, state);
    pack.commit();
    const HistoryPack again(folder.file);
    for (const auto& entry : again.entries())
        if (entry.id != empty) CHECK(entry.base.empty() == (entry.id != turned)); // Nothing is small in either form.
    CHECK(again.read(other) == song(2, 0));
    CHECK(again.read(empty).empty());
    CHECK(again.read(after) == song(1, 1));
    CHECK(again.read(unknown) == song(1, 2));
    CHECK(again.read(turned) == noise);
    CHECK(again.entries().back().stored < 1000);
}

TEST_CASE("A crash at any byte of a write loses only that write", "[unit][history]") {
    Folder folder;
    std::vector<std::string> ids;
    std::uint64_t before{};
    {
        HistoryPack pack(folder.file);
        ids = fill(pack, 3);
        pack.commit();
        before = pack.bytes();
        ids.push_back(add(pack, Kind::document, song(1, 3), ids.back()));
        ids.push_back(add(pack, Kind::checkpoint, "record"));
        pack.commit();
    }
    const auto whole = bytes_of(folder.file);
    for (auto size = std::size_t{}; size < whole.size(); ++size) {
        // From the first write, a step at a time. From the second one, every byte.
        if (size < before && size > 200 && size % 97) continue;
        write(folder.file, std::string_view(whole).substr(0, size));
        HistoryPack pack(folder.file);
        CAPTURE(size);
        REQUIRE(pack.damaged() == 0);
        if (size >= before) {
            REQUIRE(pack.entries().size() >= 3);
            REQUIRE(pack.read(ids[2]) == song(1, 2));
        }
        for (const auto& entry : pack.entries()) REQUIRE(pack.read(entry.id).size() == entry.size);
        const auto next = add(pack, Kind::document, song(1, 9), ids[2]);
        pack.commit();
        const HistoryPack again(folder.file);
        REQUIRE(again.damaged() == 0);
        REQUIRE(again.read(next) == song(1, 9));
        REQUIRE(again.entries().size() == pack.entries().size());
    }
}

TEST_CASE("Damage in a history pack never gives wrong music and spares the rest", "[unit][history]") {
    Folder folder;
    std::vector<std::string> ids;
    {
        HistoryPack pack(folder.file);
        ids.push_back(add(pack, Kind::document, song(1, 0, 40)));
        ids.push_back(add(pack, Kind::document, song(1, 1, 40), ids[0]));
        ids.push_back(add(pack, Kind::document, song(2, 0, 40)));
        ids.push_back(add(pack, Kind::document, song(2, 1, 40), ids[2]));
        ids.push_back(add(pack, Kind::checkpoint, "record"));
        pack.commit();
    }
    const std::array<std::string, 5> contents{song(1, 0, 40), song(1, 1, 40), song(2, 0, 40), song(2, 1, 40), "record"};
    const auto whole = bytes_of(folder.file);
    const HistoryPack intact(folder.file);
    // Which frame holds a byte of the file.
    std::vector<std::uint64_t> ends;
    std::uint64_t end = 10;
    for (const auto& entry : intact.entries()) ends.push_back(end += 104 + entry.stored);
    REQUIRE(end == whole.size());
    for (std::size_t at = 10; at < whole.size(); ++at) {
        auto bytes = whole;
        bytes[at] = static_cast<char>(bytes[at] ^ 0x10);
        write(folder.file, bytes);
        const auto hit = static_cast<std::size_t>(std::ranges::upper_bound(ends, at) - ends.begin());
        const HistoryPack pack(folder.file);
        CAPTURE(at, hit);
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const bool lost = i == hit || (i == 1 && hit == 0) || (i == 3 && hit == 2);
            if (!lost) REQUIRE(pack.read(ids[i]) == contents[i]);
            else REQUIRE_THROWS_AS(pack.read(ids[i]), Error);
        }
    }
    // Writing the same document again repairs it and what is based on it.
    auto bytes = whole;
    bytes[10 + 104 + 5] = static_cast<char>(bytes[10 + 104 + 5] ^ 1);
    write(folder.file, bytes);
    {
        HistoryPack pack(folder.file);
        CHECK(refusal([&] { (void)pack.read(ids[1]); }) == ErrorCode::format);
        CHECK(add(pack, Kind::document, contents[0], ids[1]) == ids[0]);
        pack.commit();
    }
    const HistoryPack repaired(folder.file);
    for (std::size_t i = 0; i < ids.size(); ++i) CHECK(repaired.read(ids[i]) == contents[i]);
}

TEST_CASE("A history pack refuses what is not its own", "[unit][history]") {
    Folder folder;
    write(folder.file, "KJ-PACK 2\nsomething");
    CHECK(refusal([&] { HistoryPack pack(folder.file); }) == ErrorCode::version);
    write(folder.file, "Something else entirely");
    CHECK(refusal([&] { HistoryPack pack(folder.file); }) == ErrorCode::format);
    CHECK(bytes_of(folder.file) == "Something else entirely");
    fs::remove(folder.file);
    HistoryPack pack(folder.file);
    (void)fill(pack, 2);
    pack.commit();
    // Another program changed the file meanwhile.
    const auto kept = bytes_of(folder.file) + "x";
    write(folder.file, kept);
    const auto id = add(pack, Kind::document, song(3, 0));
    CHECK(refusal([&] { pack.commit(); }) == ErrorCode::conflict);
    CHECK(bytes_of(folder.file) == kept);
    write(folder.file, std::string_view(kept).substr(0, kept.size() - 1));
    pack.commit();
    CHECK(HistoryPack(folder.file).read(id) == song(3, 0));
}
