// ADR-079 (#111): presets in the user's library, for instruments and inserts.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/asset_media.hpp>
#include <kj/preset_library.hpp>
#include <kj/sample_library.hpp>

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

TEST_CASE("A preset keeps its sound and brings it into another project in one step", "[unit][contract][persistence]") {
    const Folder folder;
    auto devices = make_application_devices();
    const auto presets = std::make_shared<PresetLibrary>(folder.path / "Presets");
    devices.use_presets(presets);
    fs::create_directories(folder.path);
    SampleLibrary sounds(fs::canonical(folder.path) / "Samples", fs::canonical(folder.path) / "Data");
    MediaServices media;
    media.library = [&](std::string_view id) {
        auto loaded = sounds.load(id);
        return LibraryAudio{std::move(loaded.name), std::move(loaded.content)};
    };
    const auto noise = [](float level) { return AssetMedia::create(48000, 1, std::vector<float>(4800, level)); };
    const std::array imports{Command{AdmitAudioAsset{"Hall", noise(0.1f)}}, Command{AdmitAudioAsset{"Snare", noise(0.2f)}}};

    Session first(Project{"First", 120'000, 1, {}}, devices, media);
    auto state = first.commit(0, imports).state;
    state = first.commit(state.revision, edit("tracks.add \"Hit\"\n")).state;
    const auto track = std::to_string(state.project->tracks[0].id.value);
    const auto assets = std::pair{std::to_string(state.project->assets[0].id.value), std::to_string(state.project->assets[1].id.value)};
    state = first.commit(state.revision, edit("devices.assign-instrument " + track + " \"kj.drum\"\ndevices.bind-audio " + track + " \"sample\" " + assets.second +
                                              "\ninserts.add " + track + " \"kj.convolver\" 0\n")).state;
    const auto slot = std::to_string(state.project->tracks[0].inserts[0].id.value);
    state = first.commit(state.revision, edit("inserts.bind-audio " + track + ' ' + slot + " \"ir-b\" " + assets.first + '\n')).state;
    const auto& source = state.project->tracks[0];
    const auto drum = save_device_preset(*presets, sounds, "Snare", false, *state.project, devices.effective(source.instrument), {});
    const auto room = save_device_preset(*presets, sounds, "Hall", true, *state.project, devices.effective_effect(source.inserts[0].state), {});
    const auto snare = state.project->assets[1].metadata.digest;
    CHECK(drum.sounds == std::vector<PresetSound>{{"sample", snare, "Snare"}});
    CHECK(presets->list().size() == 2);
    CHECK(presets->info(drum.id) == drum);
    CHECK(presets->rename(drum.id, "Snap").sounds == drum.sounds);
    CHECK(sounds.list().size() == 2);
    // A refused name copies no audio.
    const std::array other{Command{AdmitAudioAsset{"Other", noise(0.3f)}}, Command{BindDeviceAudio{source.id, "sample", {3}}}};
    const auto changed = first.preview(state.revision, other).state;
    CHECK(failure([&] { save_device_preset(*presets, sounds, "Snap", false, *changed.project, devices.effective(changed.project->tracks[0].instrument), {}); }) == ErrorCode::conflict);
    CHECK(sounds.list().size() == 2);

    const auto fresh = [&] { return Session(Project{"Second", 120'000, 1, {}}, devices, media); };
    const std::string devices_first = "tracks.add \"Other\"\ndevices.assign-instrument 1 \"kj.drum\"\ninserts.add 1 \"kj.convolver\" 0\n";
    const auto recall = [&](const Project& project) {
        const auto at = std::to_string(project.tracks[0].inserts[0].id.value);
        return edit("devices.apply-preset 1 " + drum.id + "\ninserts.apply-preset 1 " + at + ' ' + room.id + "\ndevices.apply-preset 1 " + drum.id + '\n');
    };
    auto second = fresh();
    const auto empty = second.commit(0, edit(devices_first)).state;
    auto applied = second.commit(empty.revision, recall(*empty.project));
    CHECK(applied.missing_sounds.empty());
    CHECK(applied.created_assets.size() == 2); // The second use takes the asset that the first one added.
    const auto& played = applied.state.project->tracks[0];
    const auto held = find_asset(*applied.state.project, played.instrument.audio_bindings.at(0).asset);
    REQUIRE(held);
    CHECK((held->name == "Snare" && held->metadata.digest == snare && held->content));
    CHECK(played.inserts[0].state.audio_bindings.at(0).id == "ir-b");
    const auto undone = second.undo(applied.state.revision).project;
    CHECK(undone->tracks == empty.project->tracks);
    CHECK(undone->assets.empty());

    // The settings are useful without the sound, so they apply and the result names it. The slot keeps its own audio.
    MediaServices none;
    Session third(Project{"Third", 120'000, 1, {}}, devices, none);
    const std::array own{Command{AdmitAudioAsset{"Kick", noise(0.4f)}}};
    state = third.commit(0, own).state;
    state = third.commit(state.revision, edit(devices_first + "devices.bind-audio 1 \"sample\" " + std::to_string(state.project->assets[0].id.value) + '\n')).state;
    applied = third.commit(state.revision, recall(*state.project));
    CHECK(applied.missing_sounds == std::vector<std::string>{"Snare", "Hall", "Snare"});
    CHECK(applied.state.project->assets.size() == 1);
    CHECK(applied.state.project->tracks[0].instrument.audio_bindings.at(0).asset == state.project->assets[0].id);
    std::ostringstream receipt;
    write_edit_receipt(receipt, state.revision, applied, false, nullptr);
    CHECK_THAT(receipt.str(), ContainsSubstring("\"missingSounds\":[\"Snare\",\"Hall\",\"Snare\"]"));

    // Only a client that may read the library sees which sounds it holds.
    std::ostringstream named, plain;
    write_preset(named, drum, devices, true);
    write_preset(plain, drum, devices, false);
    CHECK_THAT(named.str(), ContainsSubstring("\"keepsSound\":true,\"sounds\":[{\"binding\":\"sample\",\"sound\":\"" + snare));
    CHECK_THAT(plain.str(), ContainsSubstring("\"keepsSound\":true}") && !ContainsSubstring("Snare\"}"));
    // A preset without a sound stays readable for the versions of KJ before this one.
    const auto silent = presets->save("Silent", false, devices.defaults("kj.drum"));
    const auto first_line = [&](const std::string& id) {
        std::ifstream file(folder.path / "Presets" / (id + ".kjpreset"));
        std::string line;
        std::getline(file, line);
        return line;
    };
    CHECK(first_line(silent.id) == "KJ-PRESET 1");
    CHECK(first_line(drum.id) == "KJ-PRESET 2");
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
    write_preset(page, old, devices, false);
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
    write_preset_page(page, library.list(), empty_device_catalog, "test.synth", 0, 1, false);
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
