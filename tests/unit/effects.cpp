#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <fstream>
#include <random>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

std::atomic<int> effect_resets{};

// A retained stereo insert: scales by its gain parameter and swaps channels when "swap" is set.
class Scale final : public RetainedProcessor {
public:
    explicit Scale(const DeviceState& state) {
        if (const auto* value = device_value(state, "gain")) gain = static_cast<float>(std::get<double>(*value));
        if (const auto* value = device_value(state, "swap")) swap = std::get<bool>(*value);
    }
    ProcessorTiming activate() override { return {0, 8}; }
    void reset() noexcept override { ++effect_resets; }
    void process(ProcessorContext, std::span<const ProcessorEvent> events, std::span<float> left,
                 std::span<float> right) noexcept override {
        if (!events.empty()) return;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto l = left[i] * gain, r = right[i] * gain;
            left[i] = swap ? r : l;
            right[i] = swap ? l : r;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    float gain{0.5f};
    bool swap{};
};

constexpr ParameterDescriptor scale_parameters[]{
    {"gain", "Gain", "normalized", ParameterKind::continuous, 0, 1, 0, 0.5},
    {"swap", "Swap", "", ParameterKind::boolean, 0, 1, 1, false},
};

std::shared_ptr<const InstrumentProvider> scale_effect() {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.scale";
    provider->name = "Scale";
    provider->schema = 1;
    provider->parameters = scale_parameters;
    provider->create_processor = [](const DeviceState& state, ProcessorSetup) { return std::make_unique<Scale>(state); };
    return provider;
}

std::shared_ptr<const AudioAssetContent> constant(std::uint32_t frames, std::int16_t level) {
    const auto path = fs::current_path() / ("effects-constant-" + std::to_string(std::random_device{}()) + ".wav");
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

TEST_CASE("Live faults survive graph rebuilds and never leak into independent renders", "[unit][audio][isolation]") {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    catalog.admit_effect(scale_effect());
    Session session(Project{"Recovery", 120'000, 1, {}}, catalog);
    const auto setup = session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Tone", constant(800, 16384)},
                                                              AddTrack{"Input"}}).state;
    const auto track = setup.project->tracks.front().id;
    const auto state = session.commit(setup.revision, std::array<Command, 2>{
        SetTrackAudio{track, {1}, {0}}, AddInsert{track.value, "test.scale", 0}}).state;
    const auto& project = *state.project;
    const auto& insert = project.tracks.front().inserts.front();
    auto health = std::make_shared<LiveHealth>();
    const std::array bindings{ProcessorBinding{track.value, insert.id, insert.type, health, {0, 8}, 1}};
    health->latch(ProcessorFault::exited);
    health->latch(ProcessorFault::timeout);
    const auto plan = prepare_playback(project, 8000, catalog, {}, false, nullptr, bindings);
    REQUIRE(plan.effect_lanes.size() == 1);
    auto& lane = *plan.effect_lanes.front();
    CHECK_FALSE(lane.instance);
    CHECK(health->faults.load() == 1);
    CHECK(health->fault.load() == ProcessorFault::exited);
    const auto mix = prepare_mix(project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 64> left{}, right{};
    REQUIRE(mix_stereo(plan, mix, 0, left, right, *scratch));
    CHECK(left == std::array<float, 64>{});
    const auto offline = prepare_playback(project, 8000, catalog, {}, true, nullptr, bindings);
    CHECK(offline.effect_lanes.front()->instance);
    CHECK_FALSE(offline.effect_lanes.front()->monitor);
    ProcessorLease replacement;
    replacement.acquire(*catalog.processor_effect(insert.type), insert.state, {8000, 256, 2, false}, nullptr, {});
    lane.consuming = true;
    CHECK_FALSE(lane.exchange_muted(replacement));
    lane.consuming = false;
    REQUIRE(lane.exchange_muted(replacement));
    health->fault = ProcessorFault::none;
    CHECK_FALSE(lane.exchange_muted(replacement));
    REQUIRE(mix_stereo(plan, mix, 64, left, right, *scratch));
    CHECK(left[0] > 0.f);
    CHECK(health->faults.load() == 1);
}

TEST_CASE("Processor effects register separately from instruments", "[contract][architecture]") {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    catalog.admit_effect(scale_effect());
    CHECK(catalog.processor_effect("test.scale"));
    CHECK_FALSE(catalog.find("test.scale"));
    CHECK(catalog.instruments().empty());
    CHECK_THROWS_AS(catalog.admit_effect(scale_effect()), Error);
    CHECK_THROWS_AS(catalog.admit(scale_effect()), Error);
    const auto defaults = catalog.effect_defaults("test.scale");
    CHECK(defaults.parameters.size() == 2);
    CHECK(std::get<double>(*device_value(defaults, "gain")) == 0.5);

    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    const auto text = discovery.str();
    CHECK(text.find("\"id\":\"test.scale\",\"name\":\"Scale\",\"kind\":\"processor\"") != std::string::npos);
    CHECK(text.find("\"name\":\"inserts.set-parameter\"") != std::string::npos);
}

TEST_CASE("Processor inserts keep validated state, persist and process tracks and groups", "[contract][audio][persistence]") {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    catalog.admit_effect(scale_effect());
    const auto content = constant(800, 16384);
    Session session(Project{"Effects", 120'000, 1, {}}, catalog);
    const Command setup[]{AdmitAudioAsset{"Tone", content}, AddTrack{"Audio"}, AddGroup{"Bus"}};
    auto state = session.commit(0, setup).state;
    const auto track = state.project->tracks[0].id;
    const auto group = state.project->groups[0].id;
    const Command place[]{SetTrackAudio{track, {1}, {0}}};
    state = session.commit(state.revision, place).state;

    std::istringstream add("KJ-EDIT 1\ninserts.add " + std::to_string(track.value) + " \"test.scale\" 0\n");
    state = session.commit(state.revision, read_batch(add)).state;
    const auto& slot = state.project->tracks[0].inserts.at(0);
    CHECK(slot.state.type == "test.scale");
    CHECK(slot.value == 0);
    const auto id = slot.id;

    const Command scalar[]{SetInsert{track.value, id, 3}};
    CHECK_THROWS_AS(session.commit(state.revision, scalar), Error);
    const Command valued[]{AddInsert{track.value, "test.scale", 4}};
    CHECK_THROWS_AS(session.commit(state.revision, valued), Error);
    std::istringstream invalid("KJ-EDIT 1\ninserts.set-parameter " + std::to_string(track.value) + ' ' +
                               std::to_string(id.value) + " \"gain\" \"f:2\"\n");
    CHECK_THROWS_AS(session.commit(state.revision, read_batch(invalid)), Error);
    std::istringstream quarter("KJ-EDIT 1\ninserts.set-parameter " + std::to_string(track.value) + ' ' +
                               std::to_string(id.value) + " \"gain\" \"f:0.25\"\n");
    state = session.commit(state.revision, read_batch(quarter)).state;
    CHECK(std::get<double>(*device_value(state.project->tracks[0].inserts[0].state, "gain")) == 0.25);

    const Command bus[]{AddInsert{group.value, "test.scale", 0}, SetOutput{track, group}, SetTrackPan{track, -pan_limit}};
    state = session.commit(state.revision, bus).state;
    const auto bus_slot = state.project->groups[0].inserts.at(0);
    auto checkpoint = bus_slot.state;
    checkpoint.parameters.back().value = true;
    const Command swap[]{CheckpointInsertState{group.value, bus_slot.id, checkpoint}};
    state = session.commit(state.revision, swap).state;
    CHECK(std::get<bool>(*device_value(state.project->groups[0].inserts[0].state, "swap")));
    auto foreign = checkpoint;
    foreign.type = "test.other";
    const Command wrong[]{CheckpointInsertState{track.value, id, foreign}};
    CHECK_THROWS_AS(session.commit(state.revision, wrong), Error);

    std::stringstream wire;
    write_project(wire, *state.project);
    CHECK(wire.str().find("insert-device \"test.scale\" 1 2 0") != std::string::npos);
    CHECK(read_project(wire) == *state.project);
    // Decoded media stays with the session, so playback uses the committed project.
    const auto& reopened = *state.project;

    // The track insert scales by 0.25 before the hard-left pan. The group insert halves and swaps the sides.
    effect_resets = 0;
    const auto plan = prepare_playback(reopened, 8000, catalog);
    REQUIRE(plan.effect_lanes.size() == 2);
    CHECK(plan.effect_channels == std::vector<std::uint16_t>{0});
    // The track insert feeds the group insert, so their 8-frame tails add along the path.
    CHECK(plan.frames == 800 + 8 + 8);
    CHECK(plan.effect_tail == 16);
    CHECK_FALSE(plan.effect_tail_truncated);
    const auto mix = prepare_mix(reopened, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 16> left{}, right{};
    mix_stereo(plan, mix, 0, left, right, *scratch);
    CHECK(left[3] == 0.0f);
    CHECK(std::abs(right[3] - 0.5f * 0.25f * 0.5f) < 1e-5f);
    mix_stereo(plan, mix, 16, left, right, *scratch);
    CHECK(effect_resets == 2);
    mix_stereo(plan, mix, 400, left, right, *scratch);
    CHECK(effect_resets == 4);
    // The effect channel keeps running after its region ends, inside the reported tail.
    mix_stereo(plan, mix, 800, std::span(left).first(8), std::span(right).first(8), *scratch);
    CHECK(effect_resets == 6);

    auto bypassed = reopened;
    bypassed.groups[0].inserts[0].bypass = true;
    CHECK_FALSE(same_effect_lanes(reopened, bypassed));
    CHECK(same_effect_lanes(reopened, reopened));
    CHECK(uses_processor_effects(reopened, catalog));
    CHECK_FALSE(uses_processor_effects(reopened, empty_device_catalog));
    const auto fewer = prepare_playback(bypassed, 8000, catalog);
    CHECK(fewer.effect_lanes.size() == 1);

    // An unavailable effect is retained in the project and skipped by playback.
    const auto missing = prepare_playback(reopened, 8000, empty_device_catalog);
    CHECK(missing.effect_lanes.empty());
    const auto silent_mix = prepare_mix(reopened, missing, true);
    CHECK(silent_mix.routes.at(0).chain.empty());

    // An open editor receives exactly the input of its own slot, and nothing once the tap is cleared.
    auto tap = std::make_unique<EffectTap>();
    tap->slot.store(id.value);
    mix_stereo(plan, mix, 0, left, right, *scratch, {}, {}, tap.get());
    std::array<float, 64> tap_left{}, tap_right{};
    REQUIRE(tap->read(tap_left, tap_right) == left.size());
    CHECK(std::abs(tap_left[3] - 0.5f) < 1e-5f);
    CHECK(std::abs(tap_right[3] - 0.5f) < 1e-5f);
    CHECK(tap->read(tap_left, tap_right) == 0);
    tap->slot.store(0);
    mix_stereo(plan, mix, 16, left, right, *scratch, {}, {}, tap.get());
    CHECK(tap->read(tap_left, tap_right) == 0);

    // ADR-072: it can also watch one channel after its fader.
    for (const auto channel : {reopened.tracks[0].id.value, reopened.groups[0].id.value}) {
        tap->channel.store(channel);
        mix_stereo(plan, mix, 0, left, right, *scratch, {}, {}, tap.get());
        REQUIRE(tap->other.read(tap_left, tap_right) == left.size());
        CHECK(std::max(tap_left[3], tap_right[3]) == 0.125f * (channel == reopened.tracks[0].id.value ? 1.0f : 0.5f));
    }
    CHECK(std::abs(tap_right[3] - right[3]) < 1e-6f); // The group is all that the master plays.
    tap->channel.store(0);
    mix_stereo(plan, mix, 0, left, right, *scratch, {}, {}, tap.get());
    CHECK(tap->other.read(tap_left, tap_right) == 0);
}

TEST_CASE("The master bus keeps its own insert chain at channel zero", "[contract][audio][persistence]") {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    catalog.admit_effect(scale_effect());
    Session session(Project{"Master", 120'000, 1, {}}, catalog);
    auto state = session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Tone", constant(800, 16384)}, AddTrack{"Audio"}}).state;
    const auto track = state.project->tracks[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SetTrackAudio{track, {1}, {0}}}).state;

    // The batch adapter and discovery address the master chain as channel 0.
    std::istringstream add("KJ-EDIT 1\ninserts.add 0 \"test.scale\" 0\n");
    state = session.commit(state.revision, read_batch(add)).state;
    REQUIRE(state.project->master_inserts.size() == 1);
    const auto slot = state.project->master_inserts[0].id;
    std::istringstream quarter("KJ-EDIT 1\ninserts.set-parameter 0 " + std::to_string(slot.value) + " \"gain\" \"f:0.25\"\n");
    state = session.commit(state.revision, read_batch(quarter)).state;
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    CHECK(discovery.str().find("\"type\":\"channelId\",\"required\":true,\"minimum\":0") != std::string::npos);

    std::stringstream wire;
    write_project(wire, *state.project);
    CHECK(wire.str().find("\nmaster\ninsert ") != std::string::npos);
    CHECK(read_project(wire) == *state.project);

    // The master chain runs after summing and before the master gain.
    const auto plan = prepare_playback(*state.project, 8000, catalog);
    REQUIRE(plan.effect_lanes.size() == 1);
    CHECK(plan.effect_lanes[0]->owner == 0);
    const auto mix = prepare_mix(*state.project, plan, true);
    REQUIRE(mix.master_chain.size() == 1);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 16> left{}, right{};
    mix_stereo(plan, mix, 0, left, right, *scratch);
    CHECK(std::abs(left[3] - 0.5f * 0.25f) < 1e-5f);
    CHECK(std::abs(right[3] - 0.5f * 0.25f) < 1e-5f);

    auto bypassed = *state.project;
    bypassed.master_inserts[0].bypass = true;
    CHECK_FALSE(same_effect_lanes(*state.project, bypassed));
    CHECK(prepare_playback(bypassed, 8000, catalog).effect_lanes.empty());

    state = session.commit(state.revision, std::array<Command, 1>{RemoveInsert{0, slot}}).state;
    CHECK(state.project->master_inserts.empty());
    std::stringstream plain;
    write_project(plain, *state.project);
    CHECK(plain.str().find("\nmaster\n") == std::string::npos);
}

} // namespace

#include "core/WorkspaceState.hpp"

TEST_CASE("Discovered plug-ins load into the catalog on first use", "[unit][architecture]") {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    kj::ui::DeviceOffers offers;
    CHECK(offers.pending(catalog, false).empty());
    CHECK_FALSE(offers.ensure(catalog, "test.scale"));
    int loads = 0;
    offers.list = [] {
        return std::vector<kj::ui::DeviceOffer>{{"test.scale", "Scale", "KJ Tests", false},
                                                {"test.keys", "Keys", "KJ Tests", true}};
    };
    offers.prepare = [&](const std::string& type) {
        if (type != "test.scale") throw Error(ErrorCode::invalid, "Keys cannot load");
        ++loads;
        catalog.admit_effect(scale_effect());
    };
    // Each menu lists the offers of its own kind until they load.
    REQUIRE(offers.pending(catalog, false).size() == 1);
    CHECK(offers.pending(catalog, true).front().type == "test.keys");
    CHECK(offers.ensure(catalog, "test.scale"));
    CHECK(catalog.processor_effect("test.scale"));
    CHECK(offers.pending(catalog, false).empty());
    // A loaded type does not load again, an unknown type is not offered and a failure propagates.
    CHECK(offers.ensure(catalog, "test.scale"));
    CHECK(loads == 1);
    CHECK_FALSE(offers.ensure(catalog, "test.unknown"));
    CHECK_THROWS_AS(offers.ensure(catalog, "test.keys"), Error);
    CHECK(offers.pending(catalog, true).size() == 1);
}

TEST_CASE("Master-only edits protect unsaved content through history", "[persistence][contract]") {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    catalog.admit_effect(scale_effect());
    kj::ui::WorkspaceState workspace(catalog);
    const AddInsert add{0, "test.scale", 0};
    const auto check_edit = [&](Command edit) {
        workspace.commit({edit});
        CHECK(workspace.dirty());
        workspace.history(false);
        CHECK_FALSE(workspace.dirty());
        workspace.history(true);
        CHECK(workspace.dirty());
        workspace.history(false);
        CHECK_FALSE(workspace.dirty());
    };
    SECTION("creation and allocator-only undo") { check_edit(add); }
    SECTION("saved chain") {
        workspace.commit({add, add});
        std::stringstream file;
        write_project(file, *workspace.view.project);
        workspace.replace(read_project(file));
        REQUIRE_FALSE(workspace.dirty());
        const auto slots = workspace.view.project->master_inserts;
        REQUIRE(slots.size() == 2);
        const auto id = slots.front().id;
        SECTION("removal") { check_edit(RemoveInsert{0, id}); }
        SECTION("order") { check_edit(MoveInsert{0, id, 1}); }
        SECTION("bypass") { check_edit(BypassInsert{0, id, true}); }
        SECTION("parameter") { check_edit(SetInsertParameter{0, id, "gain", 0.25}); }
        SECTION("editor checkpoint") {
            auto checkpoint = slots.front().state;
            checkpoint.parameters.back().value = true;
            check_edit(CheckpointInsertState{0, id, checkpoint});
        }
    }
}

#include <kj/composition.hpp>
TEST_CASE("Native mix effects accept automation and clear their histories", "[audio][contract]") {
    auto devices = make_application_devices();
    for (std::string_view id : {"kj.gate", "kj.filter", "kj.delay", "kj.reverb"}) {
        INFO(std::string(id)); // A string_view in CAPTURE does not link with Catch2 on MSVC.
        const auto* provider = devices.processor_effect(id);
        REQUIRE(provider);
        auto state = devices.effect_defaults(id);
        auto fx = provider->create_processor(state, {8000, 4096, 2, true});
        CHECK(fx->activate().latency == 0);
        for (const auto& p : provider->parameters) {
            REQUIRE(p.automatable == (p.kind == ParameterKind::continuous));
            REQUIRE((p.kind == ParameterKind::choice || p.kind == ParameterKind::boolean || p.scale != ParameterScale::normalized));
            REQUIRE(fx->deliver(p.id, p.initial));
        }
        std::vector<float> l(4096), r(4096);
        l[0] = id == "kj.gate" ? .001f : 1.f;
        fx->process({}, {}, l, r);
        CHECK(l[0] != (id == "kj.gate" ? .001f : 1.f));
        if (id == "kj.delay") CHECK(l[2008] == .25f);
        if (id == "kj.reverb") CHECK(l[237] > 0.f);
        CHECK(std::ranges::all_of(r, [](float x) { return x == 0; }));
        fx->clear();
        std::ranges::fill(l, 0.f);
        fx->process({}, {}, l, r);
        CHECK(l == r);
        fx->deactivate();
    }
}
