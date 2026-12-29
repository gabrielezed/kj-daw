// ADR-115 (#249): the sounds that the user keeps outside any project.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/sample_library.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cmath>
#include <numbers>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>
#include <tuple>
#include <utility>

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
        return write(relative, std::vector<float>(frames, level));
    }
    std::string write(const fs::path& relative, const std::vector<float>& audio) const {
        const auto bytes = AssetMedia::create(8000, 1, audio)->encoded();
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
    CHECK(folders[2].unreadable == std::vector<std::string>{"broken.wav"});
    CHECK_THAT(page(library), ContainsSubstring("\"unreadable\":[\"broken.wav\"]"));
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

TEST_CASE("A sound loads while another import or the analysis is reading", "[unit][persistence]") {
    const Place place;
    static const SampleLibrary* reading{};
    static std::string wanted;
    wanted = place.write("Kit/Hit.wav", 0.5f);
    place.write("Other.wav", 0.4f);
    SampleLibrary library(place.own, place.data);
    library.add_folder(place.path / "Kit");
    library.scan();
    reading = &library;
    // The converter runs in the middle of the import.
    const auto imported = AssetMedia::import_converted(place.path / "Other.wav", [](std::span<const std::uint8_t> bytes) {
        CHECK(reading->load(wanted).content->metadata().frames == 800);
        return ConvertedAudio{{bytes.begin(), bytes.end()}};
    });
    CHECK(imported.content->metadata().frames == 800);
}

namespace {
// Fades a sine of the length of a short note.
std::vector<float> tone(double hz, double seconds = 1) {
    std::vector<float> audio(static_cast<std::size_t>(seconds * 8000));
    for (std::size_t i = 0; i < audio.size(); ++i) {
        const auto t = static_cast<double>(i) / 8000;
        audio[i] = static_cast<float>(0.5 * std::sin(2 * std::numbers::pi * hz * t) * std::exp(-2 * t));
    }
    return audio;
}
} // namespace

TEST_CASE("Closing KJ ends an analysis that runs", "[unit][persistence]") {
    const Place place;
    const auto id = place.write("Kit/Long.wav", tone(220, 120));
    {
        SampleLibrary library(place.own, place.data);
        library.add_folder(place.path / "Kit");
        library.start_scan();
        // The last sound left the queue, so its analysis has begun.
        const auto begun = [&] { const auto now = library.progress(); return now.analyzing && !now.waiting; };
        for (int i = 0; i < 2000 && !begun(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(begun());
        library.stop();
        CHECK_FALSE(library.progress().running);
        CHECK_FALSE(library.progress().analyzing);
    }
    // It starts again the next time.
    SampleLibrary library(place.own, place.data);
    library.start_scan();
    library.stop();
    CHECK(library.find(id).name == "Long");
}

TEST_CASE("Tags are detected once, and corrections outlive analyses, names and folders", "[unit][persistence]") {
    const Place place;
    const auto bass = place.write("Kit/Bass.wav", tone(110));
    const auto silent = place.write("Kit/Nothing.wav", 0.0f);
    {
        SampleLibrary library(place.own, place.data);
        library.add_folder(place.path / "Kit");
        library.scan();
        CHECK(library.find(bass).analysis.state == SoundAnalysis::State::waiting);
        CHECK(library.find(bass).tags == SoundTags{});
        library.analyze();
        auto sound = library.find(bass);
        CHECK(sound.analysis.state == SoundAnalysis::State::done);
        REQUIRE(sound.analysis.peak_dbfs);
        CHECK(std::abs(*sound.analysis.peak_dbfs + 6) < 0.3);
        REQUIRE(sound.tags.root);
        CHECK(sound.tags.root->value.note == 45);
        CHECK_FALSE(library.find(silent).analysis.peak_dbfs);

        CHECK(failure([&] { library.set_tag(bass, "colour", "red"); }) == ErrorCode::invalid);
        CHECK(failure([&] { library.set_tag(bass, "kind", "drum"); }) == ErrorCode::invalid);
        CHECK(failure([&] { library.set_tag(bass, "root", "128"); }) == ErrorCode::invalid);
        CHECK(failure([&] { library.set_tag(bass, "tempo", "nan"); }) == ErrorCode::invalid);
        CHECK(failure([&] { library.set_tag(std::string(64, 'a'), "root", "40"); }) == ErrorCode::missing);
        sound = library.set_tag(bass, "root", "46");
        CHECK(sound.tags.root == Tag{SoundRoot{46}});
        CHECK(library.forget_analysis(bass).analysis.state == SoundAnalysis::State::waiting);
        library.analyze();
        CHECK(library.find(bass).tags.root == Tag{SoundRoot{46}});
        library.remove_folder(place.path / "Kit");
    }
    fs::rename(place.path / "Kit/Bass.wav", place.path / "Kit/Low.wav");
    SampleLibrary again(place.own, place.data);
    again.add_folder(place.path / "Kit");
    again.scan();
    CHECK(again.find(bass).name == "Low");
    CHECK(again.find(bass).tags.root == Tag{SoundRoot{46}});
    CHECK_FALSE(again.set_tag(bass, "root", "none").tags.root);
    again.analyze();
    CHECK_FALSE(again.find(bass).tags.root);
    const auto detected = again.set_tag(bass, "root", "").tags.root;
    REQUIRE(detected);
    CHECK(detected->value.note == 45);
    CHECK(detected->origin == TagOrigin::detected);

    // A damaged file of corrections is the work of the musician: KJ reports it and never writes over it.
    again.set_tag(bass, "root", "47");
    std::ofstream(place.data / "tags", std::ios::app) << "x";
    CHECK(failure([&] { again.set_tag(bass, "root", "48"); }) == ErrorCode::format);
    SampleLibrary careful(place.own, place.data);
    careful.scan();
    CHECK(careful.find(bass).tags.root->value.note == 45);
    CHECK(fs::file_size(place.data / "tags") > 0);
}

TEST_CASE("The analysis is saved, and long recordings say why they have no tags", "[unit][persistence]") {
    const Place place;
    const auto pluck = place.write("Kit/Pluck.wav", tone(220));
    const auto lengthy = place.write("Kit/Concert.wav", 0.01f, 8000 * 601);
    std::string before;
    {
        SampleLibrary library(place.own, place.data);
        library.add_folder(place.path / "Kit");
        library.start_scan();
        const auto busy = [&] { const auto now = library.progress(); return now.running || now.analyzing || library.find(pluck).analysis.state == SoundAnalysis::State::waiting; };
        for (int i = 0; i < 1000 && library.progress().running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        for (int i = 0; i < 1000 && busy(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto sound = library.find(lengthy);
        CHECK(sound.analysis.state == SoundAnalysis::State::failed);
        CHECK_THAT(sound.analysis.problem, ContainsSubstring("10 minutes"));
        before = page(library);
        CHECK_THAT(before, ContainsSubstring("\"root\":{\"note\":57,"));
    }
    SampleLibrary again(place.own, place.data);
    again.scan();
    CHECK(again.find(pluck).analysis.state == SoundAnalysis::State::done);
    again.analyze();
    // The same text, but for the files that the scan read.
    CHECK(page(again).substr(0, before.find("\"folders\"")) == before.substr(0, before.find("\"folders\"")));
}

TEST_CASE("A search asks for tags and counts what it cannot tell", "[unit][persistence]") {
    const Place place;
    const auto loop = place.write("Kit/Rise.wav", 0.1f, 16'000), other = place.write("Kit/Fall.wav", 0.2f, 32'000);
    place.write("Kit/Mystery.wav", 0.3f, 800);
    SampleLibrary library(place.own, place.data);
    library.add_folder(place.path / "Kit");
    library.scan();
    for (const auto& [id, key, tempo] : {std::tuple(loop, "Am", "90"), std::tuple(other, "D", "150.5")}) {
        library.set_tag(id, "kind", "loop");
        library.set_tag(id, "key", key);
        library.set_tag(id, "tempo", tempo);
    }
    CHECK(library.find(loop).tags.tempo->value == SoundTempo{90'000, 3}); // Two seconds
    const auto found = [&](const char* text) {
        std::size_t unknown{};
        std::string result;
        for (const auto& sound : library.list({text, {}}, &unknown)) result += sound.name + (sound.transpose ? " " + std::to_string(*sound.transpose) : "") + ", ";
        return result + std::to_string(unknown);
    };
    CHECK(found("kind:loop") == "Fall, Rise, 1");
    CHECK(found("kind:one-shot") == "1");
    CHECK(found("kind:loop unsure:yes") == "Fall, Rise, Mystery, 1"); // The unsure ones last, and still counted.
    CHECK(found("kind:loop unsure:no") == "Fall, Rise, 1");
    CHECK(found("kind:one-shot length:1- unsure:yes") == "0"); // What a tag or the length refuses stays out.
    library.set_tag(loop, "class", "voice");
    CHECK(library.find(loop).tags.family == Tag{SoundFamily::tonal}); // Follows from the class
    CHECK(found("class:voice").starts_with("Rise"));
    CHECK_FALSE(found("sound:percussive").starts_with("Rise"));
    library.set_tag(loop, "sound", "noise");
    CHECK(library.find(loop).tags.family == Tag{SoundFamily::noise});
    library.set_tag(loop, "sound", "");
    library.set_tag(loop, "class", "");
    CHECK(found("kind:one-shot length:1-") == "0"); // The length says no, whatever the kind.
    CHECK(found("length:1.5-2.5") == "Rise, 0");
    CHECK(found("key:Am") == "Rise 0, 1");
    CHECK(found("key:c") == "Rise 0, 1"); // The relative major
    CHECK(found("key:C transpose:2") == "Fall -2, Rise 0, 1");
    CHECK(found("key:Bb transpose:4") == "Fall -4, Rise -2, 1");
    CHECK(found("tempo:90") == "Rise, 1");
    CHECK(found("tempo:179-182") == "Rise, 1");
    CHECK(found("tempo:70-") == "Fall, Rise, 1");
    CHECK(found("RISE confidence:100 tempo:45") == "Rise, 0");
    for (const auto* wrong : {"colour:red", "kind:drum", "sound:loud", "class:guitar", "key:H", "transpose:7", "tempo:", "tempo:9-1", "length:2", "root:x", "confidence:101", "tempo:-", "unsure:maybe"})
        CHECK(failure([&] { static_cast<void>(library.list({wrong, {}})); }) == ErrorCode::invalid);
}

TEST_CASE("The local user can find the file of a sound, and changes are counted", "[unit][persistence]") {
    const Place place;
    const auto hit = place.write("Kit/Hit.wav", 0.5f);
    SampleLibrary library(place.own, place.data);
    auto seen = library.changes();
    const auto changed = [&] { return std::exchange(seen, library.changes()) != seen; };
    library.add_folder(place.path / "Kit");
    CHECK(changed());
    library.scan();
    CHECK(changed());
    CHECK(library.file(hit) == place.path / "Kit/Hit.wav");
    CHECK(library.file(std::string(64, '0')).empty());
    library.set_tag(hit, "kind", "loop");
    CHECK(changed());
    library.analyze();
    CHECK(changed());
    static_cast<void>(library.list());
    CHECK_FALSE(changed());
    fs::remove(place.path / "Kit/Hit.wav");
    CHECK(library.file(hit).empty());
}
