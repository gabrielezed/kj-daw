// PLUGIN-002: devices whose request is unchanged keep running across live schedule replacement.
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include "transport/DeviceHosting.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>

namespace {
using namespace kj;

struct Counts { int created{}, retired{}; };
Counts synths, effects;
bool gone{};

// Emits its "level" while a note is held, or scales its input by it.
class Fake final : public RetainedProcessor {
public:
    Fake(Counts& log, const DeviceState& state) : counts(log) {
        if (const auto* value = device_value(state, "level")) level = static_cast<float>(std::get<double>(*value));
        ++counts.created;
    }
    ~Fake() override { ++counts.retired; }
    ProcessorTiming activate() override { return {0, 8}; }
    void reset() noexcept override { held = false; }
    bool deliver(std::string_view, ParameterValue value) noexcept override {
        level = static_cast<float>(std::get<double>(value));
        return true;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent> events, std::span<float> left,
                 std::span<float> right) noexcept override {
        if (&counts == &effects) {
            for (auto channel : {left, right}) for (auto& sample : channel) sample *= level;
            return;
        }
        for (const auto& event : events) held = event.on;
        for (auto channel : {left, right}) std::ranges::fill(channel, held ? level : 0.0f);
    }
    bool disconnected() const noexcept override { return gone; }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    Counts& counts;
    float level{0.5f};
    bool held{};
};

constexpr ParameterDescriptor level_parameter[]{
    {"level", "Level", "normalized", ParameterKind::continuous, 0, 1, 0, 0.5},
};

std::shared_ptr<const InstrumentProvider> fake(std::string_view id, Counts& log) {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = id;
    provider->name = "Fake";
    provider->schema = 1;
    provider->post_note_seconds = 1;
    provider->parameters = level_parameter;
    provider->isolated_processing = true;
    provider->create_processor = [&log](const DeviceState& state, ProcessorSetup) { return std::make_unique<Fake>(log, state); };
    return provider;
}

// The message-thread sequence of the desktop transport, without an audio device.
struct Host {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    ui::DeviceHosting hosts;
    std::shared_ptr<const PlaybackPlan> plan;
    MixPlan mix;
    unsigned rate{8000};

    Host() {
        synths = effects = {};
        gone = false;
        catalog.admit(fake("test.synth", synths));
        catalog.admit_effect(fake("test.level", effects));
    }
    void play(const Project& project) {
        hosts.observe(project, catalog);
        const auto requests = hosts.prepare(project, plan ? &mix : nullptr, rate);
        auto next = std::make_shared<const PlaybackPlan>(prepare_playback(project, rate, catalog, {}, false, nullptr, requests));
        mix = prepare_mix(project, *next, true);
        plan = std::move(next);
        hosts.published(*plan, project);
    }
    float level() const {
        MixScratch scratch;
        std::array<float, 64> left{}, right{};
        for (const auto& track : plan->processors) track.lane->next = ~std::uint64_t{};
        REQUIRE(mix_stereo(*plan, mix, 0, left, right, scratch));
        return left.back();
    }
    std::uint64_t generation(const Project& project, SlotId slot) const {
        for (const auto& record : hosts.read(project, plan.get(), false, true, 1))
            if (record.slot == slot) return record.generation;
        return 0;
    }
};

struct Song {
    Session session;
    Snapshot state;
    SlotId slot;
    explicit Song(const DeviceCatalog& catalog)
        : session(Project{"Reuse", 120'000, 4, {{{1}, "Track", {{{2}, "Phrase", {}, {960}, {1}}}}},
                          {{{1}, "Notes", {960}, {{{3}, {{0}, {960}, 60, 100}}}}}, 2}, catalog) {
        edit(AssignInstrument{{1}, "test.synth"});
        edit(AddInsert{1, "test.level", 0});
        slot = state.project->tracks.front().inserts.front().id;
    }
    const Project& edit(Command command) {
        state = session.commit(session.snapshot().revision, std::array<Command, 1>{std::move(command)}).state;
        return *state.project;
    }
};
} // namespace

TEST_CASE("Unchanged devices survive note, tempo and mixer edits", "[unit][audio][isolation]") {
    Host host;
    Song song(host.catalog);
    host.play(*song.state.project);
    CHECK((synths.created == 1 && effects.created == 1));
    CHECK(host.level() == 0.25f);
    const auto synth = host.generation(*song.state.project, {}), effect = host.generation(*song.state.project, song.slot);
    REQUIRE((synth && effect));

    host.play(song.edit(AddNote{{2}, {{480}, {240}, 64, 100}}));
    CHECK(host.plan->processors.front().events.size() == 4);
    host.play(song.edit(SetTempo{90'000}));
    CHECK((synths.created == 1 && synths.retired == 0));
    CHECK((effects.created == 1 && effects.retired == 0));
    CHECK(host.level() == 0.25f);
    // The instance did not change, so a restart request that names it stays valid.
    CHECK(host.generation(*song.state.project, {}) == synth);
    CHECK(host.generation(*song.state.project, song.slot) == effect);
}

TEST_CASE("Only the edited device restarts", "[unit][audio][isolation]") {
    Host host;
    Song song(host.catalog);
    host.play(*song.state.project);
    const auto effect = host.generation(*song.state.project, song.slot);
    host.play(song.edit(SetInsertParameter{1, song.slot, "level", 1.0}));
    CHECK(synths.created == 1);
    CHECK((effects.created == 2 && effects.retired == 1));
    CHECK(host.level() == 0.5f);
    CHECK(host.generation(*song.state.project, song.slot) != effect);

    host.play(song.edit(BypassInsert{1, song.slot, true}));
    CHECK(effects.retired == 2);
    CHECK(host.level() == 0.5f);
    CHECK(synths.created == 1);

    // Another output rate needs every device again.
    host.rate = 16000;
    host.play(*song.state.project);
    CHECK((synths.created == 2 && synths.retired == 1));
}

TEST_CASE("A device that no longer matches its request is replaced", "[unit][audio][isolation]") {
    Host host;
    Song song(host.catalog);
    host.play(*song.state.project);

    SECTION("removed automation leaves its last value behind") {
        host.play(song.edit(SetAutomation{1, song.slot, "level", {{{0}, 0}}}));
        CHECK(effects.created == 1);
        CHECK(host.level() == 0.0f);
        const auto& automated = *song.state.project;
        CHECK(keeps_automation(host.mix, automated));
        const auto& bare = song.edit(SetAutomation{1, song.slot, "level", {}});
        CHECK_FALSE(keeps_automation(host.mix, bare));
        host.play(bare);
        CHECK((effects.created == 2 && synths.created == 1));
        CHECK(host.level() == 0.25f);
    }
    SECTION("a faulted lane stays muted and is not adopted") {
        host.plan->processors.front().lane->monitor->latch(ProcessorFault::exited);
        host.play(song.edit(AddNote{{2}, {{480}, {240}, 64, 100}}));
        CHECK_FALSE(host.plan->processors.front().lane->instance);
        CHECK((synths.created == 1 && synths.retired == 1 && effects.created == 1));
        CHECK(host.level() == 0.0f);
    }
    SECTION("an exited process is not adopted") {
        gone = true;
        host.play(song.edit(AddNote{{2}, {{480}, {240}, 64, 100}}));
        CHECK((synths.created == 2 && effects.created == 2));
    }
    SECTION("a withdrawn schedule offers nothing") {
        host.plan.reset();
        host.play(*song.state.project);
        CHECK((synths.created == 2 && synths.retired == 1));
    }
    SECTION("an acknowledged live edit keeps the running instrument") {
        REQUIRE(host.plan->processors.front().lane->instance->deliver("level", 1.0));
        const auto& edited = song.edit(SetDeviceParameter{{1}, "level", 1.0});
        host.hosts.acknowledge(edited, {1});
        host.play(song.edit(AddNote{{2}, {{480}, {240}, 64, 100}}));
        CHECK(synths.created == 1);
        CHECK(host.level() == 0.5f);
        // Undoing the edit needs the earlier value back.
        song.session.undo(song.session.snapshot().revision);
        song.state = song.session.undo(song.session.snapshot().revision);
        host.play(*song.state.project);
        CHECK(synths.created == 2);
        CHECK(host.level() == 0.25f);
    }
}
