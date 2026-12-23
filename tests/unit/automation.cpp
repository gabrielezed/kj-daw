// AUTO-001 parameter automation: model, commands, persistence, API and playback.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <random>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

std::vector<double> delivered;

// Passes audio through and records automation deliveries of its "level" parameter.
class Knob final : public RetainedProcessor {
public:
    bool deliver(std::string_view id, ParameterValue value) override {
        if (id != "level" || !std::holds_alternative<double>(value)) return false;
        delivered.push_back(std::get<double>(value));
        return true;
    }
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {}
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

constexpr ParameterChoice knob_modes[]{{0, "Soft"}, {1, "Hard"}};
// DEVICE-001: only continuous parameters the provider marks automatable accept lanes.
constexpr ParameterDescriptor knob_parameters[]{
    {"level", "Level", "normalized", ParameterKind::continuous, 0, 1, 0, 0.5},
    {"mode", "Mode", "", ParameterKind::choice, 0, 1, 1, std::int32_t{0}, knob_modes},
    {"latch", "Latch", "normalized", ParameterKind::continuous, 0, 1, 0, 0.5, {}, {}, {}, "Fixed at activation", {}, {}, false}};

DeviceCatalog knobs() {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.knob";
    provider->name = "Knob";
    provider->schema = 1;
    provider->parameters = knob_parameters;
    provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Knob>(); };
    catalog.admit_effect(provider);
    return catalog;
}

// Mono PCM16 at 8 kHz holding one level.
std::shared_ptr<const AudioAssetContent> constant(std::uint32_t frames, std::int16_t level) {
    const auto path = fs::current_path() / ("automation-" + std::to_string(std::random_device{}()) + ".wav");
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

struct Setup {
    Session session;
    Snapshot state;
    TrackId track;
};

// One track playing a constant 0.5 region for one second at 120 BPM (960 ticks = 4000 frames).
Snapshot audio_track(Session& session) {
    auto state = session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Hold", constant(8000, 16384)}, AddTrack{"A"}}).state;
    const auto track = state.project->tracks[0].id;
    return session.commit(state.revision, std::array<Command, 1>{SetTrackAudio{track, {1}, {0}}}).state;
}

std::vector<float> mix_left(const Project& project, const DeviceCatalog& catalog, std::size_t frames) {
    const auto plan = prepare_playback(project, 8000, catalog);
    const auto mix = prepare_mix(project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    std::vector<float> out;
    std::array<float, 64> l{}, r{};
    for (std::uint64_t first = 0; first < frames; first += l.size()) {
        CHECK(mix_stereo(plan, mix, first, l, r, *scratch));
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

TEST_CASE("Automation lanes validate their targets and points", "[unit][automation]") {
    const auto catalog = knobs();
    Session session(Project{"Lanes", 120'000, 1, {}}, catalog);
    auto state = audio_track(session);
    const auto track = state.project->tracks[0].id.value;
    state = session.commit(state.revision, std::array<Command, 1>{
        SetAutomation{track, {}, "gain", {{{0}, silent_gain}, {{960}, 0}}}}).state;
    REQUIRE(state.project->tracks[0].automation.size() == 1);

    const auto rejects = [&](Command command) {
        CHECK_THROWS_AS(session.commit(state.revision, std::span(&command, 1)), Error);
    };
    rejects(SetAutomation{track, {}, "width", {{{0}, 0}}});                   // Unknown mixer parameter.
    rejects(SetAutomation{track, {}, "pan", {{{0}, 1001}}});                  // Out of range.
    rejects(SetAutomation{track, {}, "pan", {{{10}, 0}, {{10}, 5}}});         // Ticks must increase.
    rejects(SetAutomation{track, {77}, "level", {{{0}, 0}}});                 // Missing insert.
    rejects(SetAutomation{0, {}, "pan", {{{0}, 0}}});                         // The master has no pan.

    // Replacing, clearing and insert removal.
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track, "test.knob", 0}}).state;
    const auto slot = state.project->tracks[0].inserts[0].id;
    rejects(SetAutomation{track, slot, "mode", {{{0}, 0}}});                  // Choice parameters are not automatable.
    rejects(SetAutomation{track, slot, "latch", {{{0}, 0}}});                 // The provider opted out.
    rejects(SetAutomation{track, slot, "unknown", {{{0}, 0}}});               // Not a parameter of the effect.
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    CHECK(discovery.str().find("\"id\":\"level\"") != std::string::npos);
    CHECK(discovery.str().find("\"automatable\":true") != std::string::npos);
    CHECK(discovery.str().find("\"description\":\"Fixed at activation\",\"automatable\":false") != std::string::npos);
    state = session.commit(state.revision, std::array<Command, 2>{
        SetAutomation{track, slot, "level", {{{0}, 0}, {{960}, automation_normalized}}},
        SetAutomation{track, {}, "gain", {{{0}, -600}}}}).state;
    CHECK(state.project->tracks[0].automation.size() == 2);
    CHECK(state.project->tracks[0].automation[0].points.size() == 1);
    state = session.commit(state.revision, std::array<Command, 1>{RemoveInsert{track, slot}}).state;
    CHECK(state.project->tracks[0].automation.size() == 1);
    state = session.commit(state.revision, std::array<Command, 1>{SetAutomation{track, {}, "gain", {}}}).state;
    CHECK(state.project->tracks[0].automation.empty());
}

TEST_CASE("Automation survives save, load and the edit API", "[unit][automation]") {
    const auto catalog = knobs();
    Session session(Project{"Persist", 120'000, 1, {}}, catalog);
    auto state = audio_track(session);
    state = session.commit(state.revision, std::array<Command, 2>{AddGroup{"Bus"}, AddInsert{0, "test.knob", 0}}).state;
    const auto group = state.project->groups[0].id.value;
    const auto slot = state.project->master_inserts[0].id.value;
    std::istringstream edit("KJ-EDIT 1\nautomation.set 1 0 \"pan\" 0:-1000,960:1000\nautomation.set " + std::to_string(group) +
                            " 0 \"gain\" 480:-1200\nautomation.set 0 " + std::to_string(slot) + " \"level\" 0:250000,1920:750000\n");
    state = session.commit(state.revision, read_batch(edit)).state;
    REQUIRE(state.project->tracks[0].automation.size() == 1);
    CHECK(state.project->tracks[0].automation[0].points == std::vector<AutomationPoint>{{{0}, -1000}, {{960}, 1000}});
    CHECK(state.project->groups[0].automation.size() == 1);
    CHECK(state.project->master_automation.size() == 1);

    std::stringstream file;
    write_project(file, *state.project);
    unsigned format{};
    const auto loaded = read_project(file, &format);
    CHECK(format == project_format_version);
    CHECK(loaded.tracks[0].automation == state.project->tracks[0].automation);
    CHECK(loaded.groups[0].automation == state.project->groups[0].automation);
    CHECK(loaded.master_automation == state.project->master_automation);

    std::istringstream clear("KJ-EDIT 1\nautomation.set 1 0 \"pan\" none\n");
    CHECK(session.commit(state.revision, read_batch(clear)).state.project->tracks[0].automation.empty());
    std::istringstream bad("KJ-EDIT 1\nautomation.set 1 0 \"pan\" 0-1000\n");
    CHECK_THROWS_AS(read_batch(bad), Error);
}

TEST_CASE("Gain automation ramps the channel level", "[unit][automation][audio]") {
    const auto catalog = knobs();
    Session session(Project{"Ramp", 120'000, 1, {}}, catalog);
    auto state = audio_track(session);
    const auto track = state.project->tracks[0].id.value;
    // Silence at the start, 0 dB after one beat (4000 frames).
    state = session.commit(state.revision, std::array<Command, 1>{
        SetAutomation{track, {}, "gain", {{{0}, silent_gain}, {{960}, 0}}}}).state;
    const auto out = mix_left(*state.project, catalog, 6000);
    CHECK(out[0] == 0.0f);
    CHECK(std::abs(out[5000] - 0.5f) < 1e-3f);
    // Halfway the gain is -30 dB.
    CHECK(std::abs(out[2000] - 0.5f * std::pow(10.0f, -1.5f)) < 2e-3f);
    for (std::size_t i = 1; i < 4000; ++i) REQUIRE(out[i] >= out[i - 1]);

    // Master automation multiplies on top.
    state = session.commit(state.revision, std::array<Command, 2>{SetAutomation{track, {}, "gain", {}},
        SetAutomation{0, {}, "gain", {{{0}, -600}}}}).state;
    const auto master = mix_left(*state.project, catalog, 128);
    CHECK(std::abs(master[100] - 0.5f * std::pow(10.0f, -0.3f)) < 1e-3f);
}

// #124: a lane used to replace the fader, so an automated channel ignored it.
TEST_CASE("Volume automation runs in series before the fader", "[unit][automation][audio]") {
    const auto catalog = knobs();
    Session session(Project{"Series", 120'000, 1, {}}, catalog);
    auto state = audio_track(session);
    const auto track = state.project->tracks[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{AddGroup{"Bus"}}).state;
    const auto group = state.project->groups[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SetOutput{track, group}}).state;
    const auto level = [&](std::uint64_t channel, Command fader) {
        const std::array<Command, 2> edit{SetAutomation{channel, {}, "gain", {{{0}, -600}}}, std::move(fader)};
        return mix_left(*session.preview(state.revision, edit).state.project, catalog, 128)[100];
    };
    const auto expected = 0.5f * std::pow(10.0f, -0.6f); // -6 dB lane and -6 dB fader.
    CHECK(std::abs(level(track.value, SetTrackGain{track, -600}) - expected) < 1e-4f);
    CHECK(std::abs(level(group.value, SetGroupGain{group, -600}) - expected) < 1e-4f);
    CHECK(std::abs(level(0, SetMasterGain{-600}) - expected) < 1e-4f);
    CHECK(level(track.value, SetTrackGain{track, silent_gain}) == 0.0f);
    CHECK(level(group.value, SetGroupGain{group, silent_gain}) == 0.0f);
    CHECK(level(0, SetMasterGain{silent_gain}) == 0.0f);

    // The fader also scales a channel whose pan is automated.
    const std::array<Command, 2> panned{SetAutomation{track.value, {}, "pan", {{{0}, -500}}}, SetTrackGain{track, -600}};
    CHECK(std::abs(mix_left(*session.preview(state.revision, panned).state.project, catalog, 128)[100] -
                   0.5f * std::pow(10.0f, -0.3f)) < 1e-4f);
}

TEST_CASE("Plug-in parameter automation is delivered at block rate", "[unit][automation][audio]") {
    const auto catalog = knobs();
    Session session(Project{"Knob", 120'000, 1, {}}, catalog);
    auto state = audio_track(session);
    const auto track = state.project->tracks[0].id.value;
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track, "test.knob", 0}}).state;
    const auto slot = state.project->tracks[0].inserts[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{
        SetAutomation{track, slot, "level", {{{0}, 0}, {{960}, automation_normalized}}}}).state;
    delivered.clear();
    mix_left(*state.project, catalog, 4096);
    // One delivery per 64-frame block while the value changes, up to the block that reaches the end.
    REQUIRE(delivered.size() == 64);
    CHECK(delivered.back() == 1.0);
    CHECK(delivered.front() == 0.0);
    CHECK(std::abs(delivered[31] - 31 * 64 / 4000.0) < 1e-4);
    delivered.clear();
    mix_left(*state.project, catalog, 256);
    CHECK(delivered.size() == 4);
}

TEST_CASE("Chunked automation builds and edits lanes beyond one 1024-byte record", "[unit][automation][coverage]") {
    const auto catalog = knobs();
    Session session(Project{"Chunked", 120'000, 1, {}}, catalog);
    auto state = audio_track(session);
    const auto track = state.project->tracks[0].id.value;
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track, "test.knob", 0}}).state;
    const auto slot = state.project->tracks[0].inserts[0].id.value;

    // Build a 1,200-point trance gate in one atomic batch where every wire record stays within 1024 bytes.
    std::ostringstream batch_text;
    batch_text << "KJ-EDIT 1\n";
    std::vector<AutomationPoint> expected;
    std::string line;
    const std::string prefix = "automation.add-points " + std::to_string(track) + " 0 \"gain\" ";
    for (int i = 0; i < 1200; ++i) {
        const Tick at{i * 60};
        const int value = (i % 4 < 2) ? 0 : silent_gain;
        expected.push_back({at, value});
        const std::string token = std::to_string(at.value) + ':' + std::to_string(value);
        if (line.empty()) line = prefix + token;
        else if (line.size() + 1 + token.size() <= 960) line += ',' + token;
        else {
            REQUIRE(line.size() <= 1024);
            batch_text << line << '\n';
            line = prefix + token;
        }
    }
    if (!line.empty()) {
        REQUIRE(line.size() <= 1024);
        batch_text << line << '\n';
    }
    std::istringstream stream(batch_text.str());
    const auto commands = read_batch(stream);
    REQUIRE(commands.size() > 10);
    const auto previewed = session.preview(state.revision, commands);
    const auto committed = session.commit(state.revision, commands);
    REQUIRE(*previewed.state.project == *committed.state.project);
    REQUIRE(committed.state.project->tracks[0].automation.size() == 1);
    CHECK(committed.state.project->tracks[0].automation[0].points == expected);

    // Save/reopen round-trip and single-step undo/redo.
    std::stringstream saved;
    write_project(saved, *committed.state.project);
    const auto reopened = read_project(saved);
    CHECK(reopened.tracks[0].automation[0].points == expected);
    const auto undone = session.undo(committed.state.revision);
    CHECK(undone.project->tracks[0].automation.empty());
    state = session.redo(undone.revision);
    CHECK(state.project->tracks[0].automation[0].points == expected);

    // Upsert updates existing ticks and inserts new ticks without dropping neighbors.
    {
        std::istringstream upsert("KJ-EDIT 1\nautomation.add-points " + std::to_string(track) +
                                  " 0 \"gain\" 30:-300,60:-600\n");
        state = session.commit(state.revision, read_batch(upsert)).state;
        const auto& pts = state.project->tracks[0].automation[0].points;
        REQUIRE(pts.size() == 1201);
        CHECK(pts[0] == AutomationPoint{{0}, 0});
        CHECK(pts[1] == AutomationPoint{{30}, -300});
        CHECK(pts[2] == AutomationPoint{{60}, -600});
        CHECK(pts[3] == AutomationPoint{{120}, silent_gain});
    }

    // replace-range uses half-open [start, end): tick at start is replaced, tick at end is preserved.
    {
        std::istringstream rep("KJ-EDIT 1\nautomation.replace-range " + std::to_string(track) +
                               " 0 \"gain\" 30 120 45:-150,90:-450\n");
        state = session.commit(state.revision, read_batch(rep)).state;
        const auto& pts = state.project->tracks[0].automation[0].points;
        REQUIRE(pts.size() == 1201);
        CHECK(pts[0] == AutomationPoint{{0}, 0});
        CHECK(pts[1] == AutomationPoint{{45}, -150});
        CHECK(pts[2] == AutomationPoint{{90}, -450});
        CHECK(pts[3] == AutomationPoint{{120}, silent_gain});
    }

    // remove-range removes [start, end) and leaves end intact; clearing every point deletes the lane.
    {
        std::istringstream rem("KJ-EDIT 1\nautomation.remove-range " + std::to_string(track) + " 0 \"gain\" 0 120\n");
        state = session.commit(state.revision, read_batch(rem)).state;
        const auto& pts = state.project->tracks[0].automation[0].points;
        REQUIRE(pts.size() == 1198);
        CHECK(pts[0] == AutomationPoint{{120}, silent_gain});

        std::istringstream clear_all("KJ-EDIT 1\nautomation.remove-range " + std::to_string(track) +
                                     " 0 \"gain\" 0 1000000000\n");
        state = session.commit(state.revision, read_batch(clear_all)).state;
        CHECK(state.project->tracks[0].automation.empty());

        // Clearing an absent lane on a valid target is a no-op; replace-range creates a lane when non-empty.
        const auto noop_rev = state.revision;
        std::istringstream noop("KJ-EDIT 1\nautomation.replace-range " + std::to_string(track) +
                                " 0 \"gain\" 0 960 none\nautomation.remove-range " + std::to_string(track) +
                                " 0 \"gain\" 0 960\n");
        state = session.commit(state.revision, read_batch(noop)).state;
        CHECK(state.revision == noop_rev);

        std::istringstream create_fx("KJ-EDIT 1\nautomation.replace-range " + std::to_string(track) + " " +
                                     std::to_string(slot) + " \"level\" 0 960 0:100000,480:900000\n");
        state = session.commit(state.revision, read_batch(create_fx)).state;
        REQUIRE(state.project->tracks[0].automation.size() == 1);
        CHECK(state.project->tracks[0].automation[0].points ==
              std::vector<AutomationPoint>{{{0}, 100000}, {{480}, 900000}});
    }

    // Rejects invalid inputs and preserves failure atomicity.
    {
        std::istringstream empty_add("KJ-EDIT 1\nautomation.add-points " + std::to_string(track) + " 0 \"gain\" none\n");
        CHECK_THROWS_AS(read_batch(empty_add), Error);
        const auto rejects = [&](const std::string& text) {
            std::istringstream in("KJ-EDIT 1\n" + text + "\n");
            CHECK_THROWS_AS(session.commit(state.revision, read_batch(in)), Error);
        };
        rejects("automation.replace-range " + std::to_string(track) + " 0 \"gain\" 960 960 none");
        rejects("automation.replace-range " + std::to_string(track) + " 0 \"gain\" 100 200 200:0");
        rejects("automation.replace-range " + std::to_string(track) + " 0 \"gain\" 100 200 50:0");
        rejects("automation.remove-range " + std::to_string(track) + " 0 \"gain\" 500 400");
        rejects("automation.add-points " + std::to_string(track) + " " + std::to_string(slot) + " \"latch\" 0:100");
        rejects("automation.remove-range " + std::to_string(track) + " " + std::to_string(slot) + " \"mode\" 0 960");
        rejects("automation.remove-range 999 0 \"gain\" 0 960");
    }

    // Discovery publishes the chunked operations with reachable maxItems and slot minimum 0.
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    const auto json = discovery.str();
    CHECK(json.find("\"name\":\"automation.add-points\"") != std::string::npos);
    CHECK(json.find("\"name\":\"automation.replace-range\"") != std::string::npos);
    CHECK(json.find("\"name\":\"automation.remove-range\"") != std::string::npos);
    CHECK(json.find("\"minItems\":1,\"maxItems\":128") != std::string::npos);
    CHECK(json.find("\"minItems\":0,\"maxItems\":128") != std::string::npos);
    CHECK(json.find("\"operations\":[\"automation.set\",\"automation.add-points\",\"automation.replace-range\",\"automation.remove-range\"]") != std::string::npos);
}

TEST_CASE("Edit receipt JSON reports revision, changed and created IDs", "[unit][api]") {
    Session session(Project{"Receipt", 120'000, 1, {}});
    std::istringstream batch("KJ-EDIT 1\ntracks.add \"Lead\"\nsources.add \"Riff\" 960\ntempo.add-point 960 140000\n");
    const auto commands = read_batch(batch);
    const auto base = session.snapshot().revision;
    const auto previewed = session.preview(base, commands);
    const auto committed = session.commit(base, commands);

    std::ostringstream preview_json, commit_json;
    write_edit_receipt(preview_json, base, previewed, true);
    write_edit_receipt(commit_json, base, committed, false);
    CHECK(preview_json.str() ==
          "{\"revision\":\"0\",\"candidateRevision\":\"1\",\"changed\":true,\"created\":[\"1\"],"
          "\"createdSources\":[\"1\"],\"createdTiming\":[\"3\"],\"createdAssets\":[]}");
    CHECK(commit_json.str() ==
          "{\"revision\":\"1\",\"changed\":true,\"created\":[\"1\"],"
          "\"createdSources\":[\"1\"],\"createdTiming\":[\"3\"],\"createdAssets\":[]}");
}

} // namespace
