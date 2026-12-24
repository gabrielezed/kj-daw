// ADR-079 (#111): presets in the user's library, for instruments and inserts.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/preset_library.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <fstream>
#include <random>
#include <sstream>

namespace {
using namespace kj;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

struct Folder {
    fs::path path = fs::current_path() / ("presets-" + std::to_string(std::random_device{}()));
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

std::vector<Command> edit(const std::string& lines) {
    std::istringstream text("KJ-EDIT 1\n" + lines);
    return read_batch(text);
}

ErrorCode failure(const auto& action) {
    try { action(); } catch (const Error& error) { return error.code; }
    FAIL("The action did not fail");
    return {};
}


TEST_CASE("A preset recalls the same instrument and insert state in another project", "[unit][contract]") {
    const Folder folder;
    auto devices = make_application_devices();
    const auto library = std::make_shared<PresetLibrary>(folder.path);
    devices.use_presets(library);

    Session first(Project{"First", 120'000, 1, {}}, devices);
    auto state = first.commit(0, edit("tracks.add \"Lead\"\n")).state;
    const auto track = std::to_string(state.project->tracks[0].id.value);
    state = first.commit(state.revision, edit("devices.assign-instrument " + track + " \"kj.poly-synth\"\n"
                                              "inserts.add " + track + " \"kj.eq\" 0\n")).state;
    const auto slot = std::to_string(state.project->tracks[0].inserts[0].id.value);
    const auto plain = devices.effective(state.project->tracks[0].instrument);
    state = first.commit(state.revision, edit("devices.set-parameter " + track + " \"decay\" \"333ms\"\n")).state;
    const auto lead = devices.effective(state.project->tracks[0].instrument);
    REQUIRE(lead != plain);
    const auto insert = devices.effective_effect(state.project->tracks[0].inserts[0].state);
    const auto sound = library->save("Bright \xc3\xa8", false, lead), eq = library->save("Bright \xc3\xa8", true, insert);
    CHECK(library->list().size() == 2);
    CHECK(library->info(sound.id) == sound);
    CHECK(library->find(sound.id).state == lead);

    Session second(Project{"Second", 120'000, 1, {}}, devices);
    state = second.commit(0, edit("tracks.add \"Other\"\n")).state;
    state = second.commit(state.revision, edit("devices.assign-instrument " + track + " \"kj.poly-synth\"\n"
                                               "inserts.add " + track + " \"kj.eq\" 0\n")).state;
    const auto before = state;
    const auto apply = edit("devices.apply-preset " + track + ' ' + sound.id + "\ninserts.apply-preset " + track + ' ' + slot + ' ' + eq.id + '\n');
    const auto preview = second.preview(state.revision, apply);
    state = second.commit(state.revision, apply).state;
    CHECK(*preview.state.project == *state.project);
    CHECK(state.project->tracks[0].instrument == lead);
    CHECK(state.project->tracks[0].inserts[0].state == insert);
    auto moved = second.undo(state.revision);
    CHECK(*moved.project == *before.project);
    moved = second.redo(moved.revision);
    CHECK(*moved.project == *state.project);
    std::stringstream file;
    write_project(file, *moved.project);
    CHECK(read_project(file) == *moved.project);

    // A project keeps the state itself, so it does not need the preset any more.
    library->remove(sound.id);
    CHECK(fs::exists(folder.path / "Removed" / (sound.id + ".kjpreset")));
    CHECK(failure([&] { second.commit(moved.revision, apply); }) == ErrorCode::missing);
    CHECK(second.snapshot().revision == moved.revision);
    const auto wrong = edit("devices.apply-preset " + track + ' ' + eq.id + '\n');
    CHECK(failure([&] { second.commit(moved.revision, wrong); }) == ErrorCode::conflict);
    CHECK(failure([&] { second.commit(moved.revision, edit("devices.apply-preset " + track + " abc\n")); }) == ErrorCode::invalid);
    CHECK(second.snapshot().revision == moved.revision);
}

TEST_CASE("A preset replaces every override and keeps the bound audio", "[unit]") {
    const Folder folder;
    auto devices = make_application_devices();
    const auto library = std::make_shared<PresetLibrary>(folder.path);
    devices.use_presets(library);
    auto state = devices.defaults("kj.sampler");
    state.audio_bindings = {{"sample", {7}}};
    const auto saved = library->save("Plain", false, state);
    CHECK(library->find(saved.id).state.audio_bindings.empty());
}

TEST_CASE("A preset from another build of a device is marked and adopted, a project state is not", "[unit][contract]") {
    const Folder folder;
    InstrumentProvider provider{"test.hosted", "Hosted", 1, {}, nullptr};
    provider.fingerprint = "build-2";
    provider.sparse_parameters = true;
    provider.initial_state = [] { return DeviceState{"test.hosted", 1, {}, {2, 0}}; };
    provider.validate = [](const DeviceState& state) {
        if (state.opaque.view()[0] != 2) throw Error(ErrorCode::conflict, "Another build");
    };
    provider.adopt = [](const DeviceState& state) {
        if (state.opaque.size() != 2) throw Error(ErrorCode::format, "Broken");
        auto adopted = state;
        adopted.opaque = {2, state.opaque.view()[1]};
        return adopted;
    };
    provider.create_processor = [](const DeviceState&, ProcessorSetup) { return std::unique_ptr<RetainedProcessor>{}; };
    DeviceCatalog devices;
    devices.admit_effect(std::make_shared<const InstrumentProvider>(provider));
    const auto library = std::make_shared<PresetLibrary>(folder.path);
    devices.use_presets(library);
    const auto old = library->save("Old", true, {"test.hosted", 1, {}, {1, 7}}, "build-1");
    const auto broken = library->save("Broken", true, {"test.hosted", 1, {}, {1}}, "build-1");
    std::ostringstream page;
    write_preset(page, old, devices);
    CHECK_THAT(page.str(), ContainsSubstring("\"deviceLoaded\":true,\"otherBuild\":true"));

    Session session(Project{"Builds", 120'000, 1, {}}, devices);
    auto state = session.commit(0, edit("inserts.add 0 \"test.hosted\" 0\n")).state;
    const auto slot = state.project->master_inserts[0].id;
    const auto foreign = library->find(old.id).state;
    CHECK(failure([&] { session.commit(state.revision, std::array<Command, 1>{CheckpointInsertState{0, slot, foreign}}); }) == ErrorCode::conflict);
    const auto apply = "inserts.apply-preset 0 " + std::to_string(slot.value) + ' ';
    CHECK(failure([&] { session.commit(state.revision, edit(apply + broken.id + '\n')); }) == ErrorCode::format);
    CHECK(session.snapshot().revision == state.revision);
    state = session.commit(state.revision, edit(apply + old.id + '\n')).state;
    CHECK(state.project->master_inserts[0].state.opaque == DeviceBlob{2, 7});
}

TEST_CASE("The preset library refuses unusable names, copies and files", "[unit]") {
    const Folder folder;
    PresetLibrary library(folder.path);
    CHECK(library.list().empty());
    CHECK_FALSE(fs::exists(folder.path));
    const DeviceState state{"test.synth", 1, {}, std::vector<std::uint8_t>(1500, 0xab)};
    const auto one = library.save("One", false, state);
    CHECK(one.opaque_bytes == 1500);
    CHECK(library.find(one.id).state == state);
    CHECK(failure([&] { library.save("One", false, state); }) == ErrorCode::conflict);
    CHECK(failure([&] { library.save("", false, state); }) == ErrorCode::invalid);
    CHECK(failure([&] { library.save("Line\nbreak", false, state); }) == ErrorCode::invalid);
    CHECK(failure([&] { library.save("Nothing", false, audio_only_device); }) == ErrorCode::invalid);
    const auto two = library.save("Two", false, state);
    CHECK(failure([&] { library.rename(two.id, "One"); }) == ErrorCode::conflict);
    const auto renamed = library.rename(two.id, "Three");
    CHECK(renamed.id == two.id);
    CHECK(renamed.created == two.created);
    CHECK(library.find(two.id).name == "Three");
    CHECK(failure([&] { library.find("../../secret"); }) == ErrorCode::invalid);

    const auto path = folder.path / (one.id + ".kjpreset");
    std::string text;
    { std::ifstream in(path, std::ios::binary); text.assign(std::istreambuf_iterator<char>(in), {}); }
    const auto replace = [&](std::string_view bytes) {
        std::ofstream(path, std::ios::binary | std::ios::trunc).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    };
    auto damaged = text;
    damaged[damaged.find("abab")] = 'c';
    for (const auto& bytes : {damaged, text.substr(0, text.size() / 2), std::string{}}) {
        replace(bytes);
        CHECK(failure([&] { library.find(one.id); }) == ErrorCode::format);
    }
    replace(std::string(2 * 1024 * 1024, 'x'));
    CHECK(failure([&] { library.find(one.id); }) == ErrorCode::limit);
    CHECK(library.list().size() == 1); // The damaged file does not hide the other preset.
    std::ostringstream page;
    write_preset_page(page, library.list(), empty_device_catalog, "test.synth", 0, 1);
    CHECK_THAT(page.str(), ContainsSubstring("\"name\":\"Three\"") && ContainsSubstring("\"total\":1,\"offset\":0,\"nextOffset\":null"));
}

TEST_CASE("Preset files pass through the provider and are checked before they are read", "[unit][contract]") {
    const Folder folder;
    fs::create_directories(folder.path);
    auto devices = make_application_devices();
    CHECK(failure([&] { preset_file_provider(devices, "kj.poly-synth"); }) == ErrorCode::invalid);
    CHECK(failure([&] { preset_file_provider(devices, "test.absent"); }) == ErrorCode::missing);

    // The format of this test: "TST1", the opaque state and one byte for each explicit value.
    auto provider = *devices.find("kj.poly-synth");
    int reads{};
    provider.id = "test.hosted";
    DevicePresetFiles files{".tst", 64};
    files.check = [](std::span<const std::uint8_t> header) {
        if (std::string(header.begin(), header.begin() + std::min<std::ptrdiff_t>(4, std::ssize(header))) != "TST1")
            throw Error(ErrorCode::format, "Another format");
    };
    files.read = [&reads](std::span<const std::uint8_t> bytes) {
        ++reads;
        DeviceState state{"test.hosted", 1};
        state.opaque = std::vector<std::uint8_t>(bytes.begin() + 4, bytes.end());
        return state;
    };
    files.write = [](const DeviceState& state) {
        std::vector<std::uint8_t> bytes{'T', 'S', 'T', '1'};
        bytes.insert(bytes.end(), state.opaque.view().begin(), state.opaque.view().end());
        bytes.insert(bytes.end(), state.parameters.size(), 0xff);
        return bytes;
    };
    provider.preset_files = files;

    DevicePreset preset;
    preset.state = DeviceState{"test.hosted", 1};
    preset.state.parameters.push_back({"decay", std::int32_t{3}});
    preset.state.opaque = std::vector<std::uint8_t>{1, 2, 3};
    const auto bytes = encode_preset_file(provider, preset);
    CHECK(bytes == std::vector<std::uint8_t>{'T', 'S', 'T', '1', 1, 2, 3, 0xff});
    preset.state.type = "test.other";
    CHECK(failure([&] { encode_preset_file(provider, preset); }) == ErrorCode::conflict);

    const auto path = fs::absolute(folder.path) / "Sound.TST";
    write_preset_file(path, bytes, false);
    CHECK(failure([&] { write_preset_file(path, bytes, false); }) == ErrorCode::conflict);
    write_preset_file(path, bytes, true);
    CHECK(read_preset_file(provider, open_preset_file(provider, path)).opaque.size() == 4);
    CHECK(reads == 1);

    const auto refused = [&](const char* name, const std::string& content) {
        const auto file = fs::absolute(folder.path) / name;
        std::ofstream(file, std::ios::binary) << content;
        return failure([&] { open_preset_file(provider, file); });
    };
    CHECK(refused("empty.tst", "") == ErrorCode::format);
    CHECK(refused("other.tst", "XST1 content") == ErrorCode::format);
    CHECK(refused("large.tst", "TST1" + std::string(61, 'x')) == ErrorCode::limit);
    CHECK(refused("name.txt", "TST1 content") == ErrorCode::format);
    CHECK(reads == 1);
}

} // namespace
