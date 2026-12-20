#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <sstream>

namespace {
using namespace kj;

class Knob final : public RetainedProcessor {
public:
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {}
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

constexpr ParameterDescriptor knob_parameters[]{
    {"level", "Level", "normalized", ParameterKind::continuous, 0, 1, 0, 0.5}};

const DeviceCatalog& knobs() {
    static const auto catalog = [] {
        DeviceCatalog result{std::span<const InstrumentProvider* const>{}, {}};
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = "test.knob";
        provider->name = "Knob";
        provider->schema = 1;
        provider->parameters = knob_parameters;
        provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Knob>(); };
        result.admit_effect(provider);
        return result;
    }();
    return catalog;
}

Project edited(const Project& project, const std::string& records) {
    Session session(project, knobs());
    std::istringstream batch("KJ-EDIT 1\n" + records);
    const auto commands = read_batch(batch);
    return *session.commit(session.snapshot().revision, commands).state.project;
}

Project base() {
    Project empty;
    empty.name = "Combine";
    return edited(empty, "sources.add \"Riff\" 3840\n"
                            "tracks.add \"Keys\"\n");
}

std::uint64_t first_source(const Project& p) { return p.sources.front().id.value; }
std::uint64_t first_track(const Project& p) { return p.tracks.front().id.value; }

std::string plan_text(const CombinePlan& plan) {
    std::ostringstream out;
    write_combine_plan(out, plan);
    return out.str();
}

} // namespace

TEST_CASE("Combination takes changes made only by theirs and keeps ours", "[unit]") {
    auto b = base();
    const auto source = std::to_string(first_source(b)), track = std::to_string(first_track(b));
    b = edited(b, "sources.add-note " + source + " 0 480 60 100\n"
                 "clips.place-source " + source + " " + track + " \"Riff\" 0\n");
    const auto note = std::to_string(b.sources.front().notes.front().id.value);

    const auto ours = edited(b, "tracks.set-gain " + track + " -300\n"
                               "midi.edit-note " + note + " 0 480 60 90\n");
    const auto theirs = edited(b, "tracks.rename " + track + " \"Piano\"\n"
                                 "sources.add-note " + source + " 960 240 64 80\n"
                                 "master.set-gain -100\n"
                                 "sources.add \"Bass\" 1920\n"
                                 "tracks.add \"Low\"\n"
                                 "tempo.add-point 3840 90000\n");
    // Theirs' new clip refers to entities it created itself.
    const std::string bass = std::to_string(theirs.sources.back().id.value);
    const std::string low = std::to_string(theirs.tracks.back().id.value);
    const auto theirs_final = edited(theirs, "clips.place-source " + bass + " " + low + " \"Line\" 1920\n");

    const auto plan = combine_projects(b, ours, theirs_final, {}, knobs());
    INFO(plan_text(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());

    std::string text = "KJ-EDIT 1\n";
    for (const auto& step : plan.steps) text += step.record + '\n';
    std::istringstream batch(text);
    Session session(ours, empty_device_catalog);
    const auto combined = *session.commit(session.snapshot().revision, read_batch(batch)).state.project;

    // Ours' edits survive and theirs' arrive, with theirs' new entities under IDs ours allocates.
    REQUIRE(combined.tracks.size() == 2);
    CHECK(combined.tracks[0].mix.gain == -300);
    CHECK(combined.tracks[0].name == "Piano");
    CHECK(combined.tracks[1].name == "Low");
    CHECK(combined.master_gain == -100);
    CHECK(combined.tempos.size() == 2);
    REQUIRE(combined.sources.size() == 2);
    REQUIRE(combined.sources[0].notes.size() == 2);
    CHECK(combined.sources[0].notes[0].data.velocity == 90);
    CHECK(combined.sources[0].notes[1].data.pitch == 64);
    REQUIRE(combined.tracks[1].clips.size() == 1);
    CHECK(combined.tracks[1].clips[0].name == "Line");
    CHECK(combined.tracks[1].clips[0].source == combined.sources[1].id);
    CHECK(plan.steps.size() == 7);
    CHECK(!plan.created.empty());
}

TEST_CASE("Combination reports conflicts and takes theirs on request", "[unit]") {
    const auto b = base();
    const auto track = std::to_string(first_track(b));
    const auto ours = edited(b, "tracks.rename " + track + " \"Ours\"\n");
    const auto theirs = edited(b, "tracks.rename " + track + " \"Theirs\"\n");

    const auto plan = combine_projects(b, ours, theirs, {});
    REQUIRE(plan.conflicts.size() == 1);
    CHECK(plan.conflicts[0].entity == "track:" + track);
    CHECK(plan.conflicts[0].field == "name");
    CHECK(plan.conflicts[0].ours == "\"Ours\"");
    CHECK(plan.conflicts[0].theirs == "\"Theirs\"");
    CHECK(plan.steps.empty());
    CHECK(plan_text(plan).find("\"conflicts\":[{\"entity\":\"track:" + track + "\",\"field\":\"name\"") != std::string::npos);

    const std::vector<std::string> take{"track:" + track};
    const auto taken = combine_projects(b, ours, theirs, take);
    CHECK(taken.conflicts.empty());
    REQUIRE(taken.steps.size() == 1);
    CHECK(taken.steps[0].record == "tracks.rename " + track + " \"Theirs\"");
}

TEST_CASE("Combination treats removal against an edit as a conflict", "[unit]") {
    const auto b = base();
    const auto source = std::to_string(first_source(b));
    const auto ours = edited(b, "sources.rename " + source + " \"Hook\"\n");
    const auto theirs = edited(b, "sources.remove " + source + "\n");
    const auto plan = combine_projects(b, ours, theirs, {});
    REQUIRE(plan.conflicts.size() == 1);
    CHECK(!plan.conflicts[0].theirs);
    CHECK(combine_projects(b, b, theirs, {}).steps.size() == 1);
}

TEST_CASE("Combination lists what it cannot combine", "[unit]") {
    const auto b = base();
    auto theirs = b;
    theirs.name = "Renamed";
    const auto plan = combine_projects(b, b, theirs, {});
    REQUIRE(plan.unsupported.size() == 1);
    CHECK(plan.unsupported[0].entity == "project");
    CHECK(plan.unsupported[0].field == "name");
}

TEST_CASE("Combination removes an owner without removing its contents first", "[unit]") {
    auto b = base();
    const auto source = std::to_string(first_source(b)), track = std::to_string(first_track(b));
    b = edited(b, "sources.add-note " + source + " 0 480 60 100\n"
                  "clips.place-source " + source + " " + track + " \"Riff\" 0\n"
                  "automation.set " + track + " 0 \"gain\" 0:0,960:-600\n");
    const auto theirs = edited(b, "tracks.remove " + track + "\n");
    const auto plan = combine_projects(b, b, theirs, {});
    CHECK(plan.unsupported.empty());
    REQUIRE(plan.steps.size() == 1);
    CHECK(plan.steps[0].record == "tracks.remove " + track);
}

TEST_CASE("Combination carries automation lanes", "[unit]") {
    const auto b = base();
    const auto track = std::to_string(first_track(b));
    const auto theirs = edited(b, "automation.set " + track + " 0 \"pan\" 0:-1000,960:0,1920:1000\n");
    const auto plan = combine_projects(b, b, theirs, {});
    CHECK(plan.unsupported.empty());
    REQUIRE(plan.steps.size() == 1);
    CHECK(plan.steps[0].record == "automation.set " + track + " 0 \"pan\" 0:-1000,960:0,1920:1000");
    const auto cleared = combine_projects(theirs, theirs, b, {});
    REQUIRE(cleared.steps.size() == 1);
    CHECK(cleared.steps[0].record == "automation.set " + track + " 0 \"pan\" none");
}

TEST_CASE("Combination carries routing and insert settings", "[unit]") {
    auto b = edited(base(), "groups.add \"Bus\"\n");
    const auto track = std::to_string(first_track(b)), group = std::to_string(b.groups.front().id.value);
    b = edited(b, "inserts.add " + track + " \"test.knob\" 0\n");
    const auto slot = std::to_string(b.tracks.front().inserts.front().id.value);
    const auto theirs = edited(b, "routing.output " + track + " " + group + "\n"
                                  "routing.send " + track + " " + group + " -600\n"
                                  "inserts.bypass " + track + " " + slot + " 1\n"
                                  "inserts.set-parameter " + track + " " + slot + " \"level\" \"f:0.25\"\n");
    const auto plan = combine_projects(b, b, theirs, {}, knobs());
    INFO(plan_text(plan));
    CHECK(plan.unsupported.empty());
    REQUIRE(plan.steps.size() == 4);
    Session session(b, knobs());
    std::string text = "KJ-EDIT 1\n";
    for (const auto& step : plan.steps) text += step.record + '\n';
    std::istringstream batch(text);
    CHECK(*session.commit(session.snapshot().revision, read_batch(batch)).state.project == theirs);
}

TEST_CASE("Combination ignores shifted positions and reports reordering", "[unit]") {
    const auto b = edited(base(), "tracks.add \"Second\"\ntracks.add \"Third\"\n");
    const auto first = std::to_string(first_track(b)), third = std::to_string(b.tracks[2].id.value);
    const auto removed = combine_projects(b, b, edited(b, "tracks.remove " + first + "\n"), {}, knobs());
    CHECK(removed.unsupported.empty());
    CHECK(removed.steps.size() == 1);
    const auto moved = combine_projects(b, b, edited(b, "tracks.move " + third + " 0 0\n"), {}, knobs());
    REQUIRE(moved.unsupported.size() == 1);
    CHECK(moved.unsupported[0].entity == "tracks");
    CHECK(moved.steps.empty());
}

TEST_CASE("Combination compares device states as their providers read them", "[unit]") {
    auto b = edited(base(), "inserts.add 1 \"test.knob\" 0\n");
    for (const auto& state : {DeviceState{}, DeviceState{"test.knob", 1, {}}}) {
        auto sparse = b;
        sparse.tracks[0].inserts[0].state = state;
        const auto slot = std::to_string(sparse.tracks[0].inserts[0].id.value);
        const auto ours = edited(b, "inserts.set-parameter 1 " + slot + " \"level\" \"f:0.25\"\n");
        const auto plan = combine_projects(sparse, ours, sparse, {}, knobs());
        INFO(plan_text(plan));
        CHECK(plan.unsupported.empty());
        CHECK(plan.steps.empty());
        const auto back = combine_projects(ours, ours, sparse, {}, knobs());
        INFO(plan_text(back));
        CHECK(back.unsupported.empty());
        REQUIRE(back.steps.size() == 1);
        CHECK(back.steps[0].record == "inserts.set-parameter 1 " + slot + " \"level\" \"f:0.5\"");
    }
}
