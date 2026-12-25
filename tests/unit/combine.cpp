#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/project_diff.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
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
    CHECK(taken.unused_take.empty());
    CHECK(plan_text(taken).ends_with(",\"unusedTake\":[]}"));

    // #187: take only resolves conflicts. A key without one is reported and changes nothing.
    const std::vector<std::string> odd{"track:" + track, "track:999", "tempo", "source:" + std::to_string(first_source(b))};
    const auto reported = combine_projects(b, ours, theirs, odd);
    CHECK(reported.steps.size() == 1);
    CHECK(reported.unused_take == std::vector<std::string>{"source:" + std::to_string(first_source(b)), "tempo", "track:999"});
    CHECK(plan_text(reported).find("\"unusedTake\":[\"source:") != std::string::npos);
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

TEST_CASE("Combination ignores shifted positions and reorders tracks cleanly", "[unit]") {
    const auto b = edited(base(), "tracks.add \"Second\"\ntracks.add \"Third\"\n");
    const auto first = std::to_string(first_track(b)), third = std::to_string(b.tracks[2].id.value);
    const auto removed = combine_projects(b, b, edited(b, "tracks.remove " + first + "\n"), {}, knobs());
    CHECK(removed.unsupported.empty());
    CHECK(removed.steps.size() == 1);
    const auto theirs_moved = edited(b, "tracks.move " + third + " 0 0\n");
    const auto moved = combine_projects(b, b, theirs_moved, {}, knobs());
    INFO(plan_text(moved));
    CHECK(moved.unsupported.empty());
    CHECK(moved.conflicts.empty());
    REQUIRE(moved.steps.size() == 1);
    CHECK(moved.steps[0].operation == "tracks.move");
    Session session(b, knobs());
    std::istringstream batch("KJ-EDIT 1\n" + moved.steps[0].record + "\n");
    CHECK(*session.commit(session.snapshot().revision, read_batch(batch)).state.project == theirs_moved);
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

TEST_CASE("Combination does not remove a container holding work ours added", "[unit]") {
    auto b = base();
    const auto source = std::to_string(first_source(b)), track = std::to_string(first_track(b));
    b = edited(b, "tracks.add \"Spare\"\nsources.add \"Spare\" 960\n");
    const auto spare_track = std::to_string(b.tracks[1].id.value), spare_source = std::to_string(b.sources[1].id.value);

    // Theirs deletes a track on which ours placed a clip.
    const auto ours = edited(b, "clips.place-source " + source + " " + spare_track + " \"Mine\" 0\n"
                                "sources.add-note " + spare_source + " 0 240 60 100\n");
    const auto theirs = edited(b, "tracks.remove " + spare_track + "\nsources.remove " + spare_source + "\n");
    const auto plan = combine_projects(b, ours, theirs, {}, knobs());
    INFO(plan_text(plan));
    CHECK(plan.steps.empty());
    REQUIRE(plan.conflicts.size() == 2);
    CHECK(plan.conflicts[0].entity == "track:" + spare_track);
    CHECK(plan.conflicts[1].entity == "source:" + spare_source);
    CHECK(plan.conflicts[1].field.starts_with("note:"));

    const std::vector<std::string> take{"track:" + spare_track, "source:" + spare_source};
    CHECK(combine_projects(b, ours, theirs, take, knobs()).steps.size() == 2);

    // Ours deletes the track and source on which theirs placed work.
    const auto removed = combine_projects(b, theirs, ours, {}, knobs());
    INFO(plan_text(removed));
    CHECK(removed.steps.empty());
    REQUIRE(removed.conflicts.size() == 2);
    CHECK(removed.conflicts[0].field == "source:" + spare_source);
    CHECK(removed.conflicts[1].field == "track:" + spare_track);
    (void) track;
}

TEST_CASE("Combination adds theirs' patterns and places them under remapped IDs", "[unit]") {
    const auto b = base();
    const auto ours = edited(b, "patterns.add \"Ours\" 960\n");
    const auto theirs = edited(b, "patterns.add \"Theirs\" 1920\n");
    REQUIRE(ours.patterns.front().id == theirs.patterns.front().id);
    const auto pattern = std::to_string(theirs.patterns.front().id.value);
    const auto placed = edited(theirs, "pattern-placements.add " + pattern + " 0\n");
    const auto plan = combine_projects(b, ours, placed, {}, knobs());
    INFO(plan_text(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    REQUIRE(plan.steps.size() == 2);
    Session session(ours, knobs());
    std::string text = "KJ-EDIT 1\n";
    for (const auto& s : plan.steps) text += s.record + '\n';
    std::istringstream batch(text);
    const auto combined = *session.commit(session.snapshot().revision, read_batch(batch)).state.project;
    REQUIRE(combined.patterns.size() == 2);
    CHECK(combined.patterns[0].name == "Ours");
    CHECK(combined.patterns[1].name == "Theirs");
    REQUIRE(combined.pattern_placements.size() == 1);
    CHECK(combined.pattern_placements[0].pattern == combined.patterns[1].id);
}

namespace {

Project apply_plan(const Project& start, const CombinePlan& plan, const DeviceCatalog& devices) {
    Session session(start, devices);
    for (std::size_t first = 0; first < plan.steps.size(); first += max_batch) {
        std::string text = "KJ-EDIT 1\n";
        for (std::size_t i = first; i < std::min(plan.steps.size(), first + max_batch); ++i)
            text += plan.steps[i].record + '\n';
        std::istringstream batch(text);
        session.commit(session.snapshot().revision, read_batch(batch));
    }
    return *session.snapshot().project;
}

std::shared_ptr<const AudioAssetContent> synthetic_wav(std::uint32_t frames, std::int16_t step = 2) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("combine-wav-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R', 'I', 'F', 'F'};
    const auto u32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    const auto u16 = [&](std::uint16_t v) {
        bytes.push_back(static_cast<std::uint8_t>(v));
        bytes.push_back(static_cast<std::uint8_t>(v >> 8));
    };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n)
        u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(n * static_cast<std::uint32_t>(step))));
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return content;
}

} // namespace

TEST_CASE("Combination reorders tracks, inserts and pattern lanes and conflicts on competing reorders", "[unit]") {
    // 1. Track reorder conflict and take resolution.
    {
        const auto b = edited(base(), "tracks.add \"Second\"\ntracks.add \"Third\"\n");
        const auto second = std::to_string(b.tracks[1].id.value), third = std::to_string(b.tracks[2].id.value);
        const auto ours = edited(b, "tracks.move " + second + " 0 0\n");
        const auto theirs = edited(b, "tracks.move " + third + " 0 0\n");
        const auto conflict = combine_projects(b, ours, theirs, {}, knobs());
        REQUIRE(conflict.conflicts.size() == 1);
        CHECK(conflict.conflicts[0].entity == "tracks");
        CHECK(conflict.conflicts[0].field == "position");
        CHECK(conflict.steps.empty());

        const std::vector<std::string> take{"tracks"};
        const auto resolved = combine_projects(b, ours, theirs, take, knobs());
        CHECK(resolved.conflicts.empty());
        CHECK(resolved.unsupported.empty());
        const auto merged = apply_plan(ours, resolved, knobs());
        REQUIRE(merged.tracks.size() == 3);
        CHECK(merged.tracks[0].id == b.tracks[2].id);
        CHECK(merged.tracks[1].id == b.tracks[0].id);
        CHECK(merged.tracks[2].id == b.tracks[1].id);
    }

    // 2. Insert reorder and competing insert reorder conflict.
    {
        auto b = edited(base(), "inserts.add 1 \"test.knob\" 0\ninserts.add 1 \"test.knob\" 0\ninserts.add 1 \"test.knob\" 0\n");
        const auto s1 = std::to_string(b.tracks[0].inserts[1].id.value);
        const auto s2 = std::to_string(b.tracks[0].inserts[2].id.value);
        const auto theirs = edited(b, "inserts.move 1 " + s2 + " 0\n");
        const auto plan = combine_projects(b, b, theirs, {}, knobs());
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        CHECK(apply_plan(b, plan, knobs()).tracks[0].inserts[0].id == b.tracks[0].inserts[2].id);

        const auto ours = edited(b, "inserts.move 1 " + s1 + " 0\n");
        const auto conflict = combine_projects(b, ours, theirs, {}, knobs());
        REQUIRE(conflict.conflicts.size() == 1);
        CHECK(conflict.conflicts[0].entity == "track:1");
        CHECK(conflict.conflicts[0].field == "position");
    }

    // 3. Pattern lane reorder and competing lane reorder conflict.
    {
        auto b = edited(base(), "tracks.add \"Second\"\ntracks.add \"Third\"\npatterns.add \"P\" 1920\n");
        const auto pat = std::to_string(b.patterns[0].id.value);
        b = edited(b, "pattern-lanes.add " + pat + " 1 \"L1\" 0\n"
                      "pattern-lanes.add " + pat + " " + std::to_string(b.tracks[1].id.value) + " \"L2\" 0\n"
                      "pattern-lanes.add " + pat + " " + std::to_string(b.tracks[2].id.value) + " \"L3\" 0\n");
        const auto l1 = std::to_string(b.patterns[0].lanes[1].id.value);
        const auto l2 = std::to_string(b.patterns[0].lanes[2].id.value);
        const auto theirs = edited(b, "pattern-lanes.reorder " + pat + " " + l2 + " 0\n");
        const auto plan = combine_projects(b, b, theirs, {}, knobs());
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        CHECK(apply_plan(b, plan, knobs()).patterns[0].lanes[0].id == b.patterns[0].lanes[2].id);

        const auto ours = edited(b, "pattern-lanes.reorder " + pat + " " + l1 + " 0\n");
        const auto conflict = combine_projects(b, ours, theirs, {}, knobs());
        REQUIRE(conflict.conflicts.size() == 1);
        CHECK(conflict.conflicts[0].entity == "pattern:" + pat);
        CHECK(conflict.conflicts[0].field == "position");
    }
}

TEST_CASE("Combination adds and removes inserts and protects inserts changed in ours", "[unit]") {
    auto b = edited(base(), "inserts.add 1 \"test.knob\" 0\n");
    const auto slot = std::to_string(b.tracks[0].inserts[0].id.value);

    // Adding an insert with bypass, parameter and automation on the new slot.
    auto theirs_add = edited(b, "inserts.add 1 \"test.knob\" 0\n");
    const auto new_slot = std::to_string(theirs_add.tracks[0].inserts[1].id.value);
    theirs_add = edited(theirs_add,
                        "inserts.set-parameter 1 " + new_slot + " \"level\" \"f:0.8\"\n"
                        "inserts.bypass 1 " + new_slot + " 1\n"
                        "automation.set 1 " + new_slot + " \"level\" 0:100000,960:900000\n");
    const auto add_plan = combine_projects(b, b, theirs_add, {}, knobs());
    INFO(plan_text(add_plan));
    CHECK(add_plan.conflicts.empty());
    CHECK(add_plan.unsupported.empty());
    const auto added = apply_plan(b, add_plan, knobs());
    REQUIRE(added.tracks[0].inserts.size() == 2);
    CHECK(added.tracks[0].inserts[1].bypass);
    REQUIRE(added.tracks[0].automation.size() == 1);
    CHECK(added.tracks[0].automation[0].slot == added.tracks[0].inserts[1].id);

    // Removing an untouched insert succeeds; removing an insert whose state or automation ours changed conflicts.
    const auto theirs_rm = edited(b, "inserts.remove 1 " + slot + "\n");
    const auto clean_rm = combine_projects(b, b, theirs_rm, {}, knobs());
    CHECK(clean_rm.conflicts.empty());
    CHECK(clean_rm.unsupported.empty());
    CHECK(apply_plan(b, clean_rm, knobs()).tracks[0].inserts.empty());

    const auto ours_edited = edited(b, "inserts.set-parameter 1 " + slot + " \"level\" \"f:0.2\"\n");
    const auto conflict_param = combine_projects(b, ours_edited, theirs_rm, {}, knobs());
    REQUIRE(conflict_param.conflicts.size() == 1);
    CHECK(conflict_param.conflicts[0].entity == "track:1/slot:" + slot);
    CHECK(conflict_param.steps.empty());

    const auto ours_auto = edited(b, "automation.set 1 " + slot + " \"level\" 0:250000\n");
    const auto conflict_auto = combine_projects(b, ours_auto, theirs_rm, {}, knobs());
    REQUIRE(conflict_auto.conflicts.size() == 1);
    CHECK(conflict_auto.conflicts[0].entity == "track:1/slot:" + slot);
    CHECK(conflict_auto.conflicts[0].field == "track:1/automation:" + slot + ":level");
    CHECK(conflict_auto.steps.empty());
}

TEST_CASE("Combination combines audio items and takes and reports audio item conflicts", "[unit]") {
    Session init(Project{"Audio", 120'000, 1, {}});
    const auto wav1 = synthetic_wav(8000, 2), wav2 = synthetic_wav(8000, 5);
    const auto s0 = init.commit(0, std::array<Command, 4>{
        AdmitAudioAsset{"TakeA", wav1}, AdmitAudioAsset{"TakeB", wav2},
        AddTrack{"Vox"}, AddTrack{"Alt"}});
    const auto b_base = *s0.state.project;
    const auto a1 = std::to_string(b_base.assets[0].id.value);
    const auto a2 = std::to_string(b_base.assets[1].id.value);
    const auto t1 = std::to_string(b_base.tracks[0].id.value);
    const auto t2 = std::to_string(b_base.tracks[1].id.value);
    const auto b = edited(b_base, "audio-regions.add " + t1 + " " + a1 + " 0 0 4000\n");
    const auto item = std::to_string(b.tracks[0].regions[0].id.value);

    // Move, trim, fades, properties, group, add-take, set-take-gain, select-take.
    const auto theirs = edited(b,
        "audio-regions.move " + item + " " + t2 + " 480\n"
        "audio-regions.trim " + item + " 480 200 3000\n"
        "audio-regions.set-fades " + item + " 100 150\n"
        "audio-regions.set-properties " + item + " -300 1 1 3\n"
        "audio-regions.set-group " + item + " 2\n"
        "audio-regions.add-take " + item + " " + a2 + " 100 1\n"
        "audio-regions.set-take-gain " + item + " 450\n");
    const auto plan = combine_projects(b, b, theirs, {}, knobs());
    INFO(plan_text(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    const auto merged = apply_plan(b, plan, knobs());
    CHECK(diff_projects(merged, theirs).changes.empty());

    // Removing a take combines cleanly.
    const auto theirs_rm_take = edited(theirs, "audio-regions.remove-take " + item + " 0 0\n");
    const auto rm_take_plan = combine_projects(theirs, theirs, theirs_rm_take, {}, knobs());
    INFO(plan_text(rm_take_plan));
    CHECK(rm_take_plan.conflicts.empty());
    CHECK(rm_take_plan.unsupported.empty());
    CHECK(diff_projects(apply_plan(theirs, rm_take_plan, knobs()), theirs_rm_take).changes.empty());

    // Competing audio item gain edit produces a conflict.
    const auto ours_prop = edited(b, "audio-regions.set-properties " + item + " -150 0 0 0\n");
    const auto conflict = combine_projects(b, ours_prop, theirs, {}, knobs());
    CHECK(std::ranges::any_of(conflict.conflicts, [&](const CombineConflict& c) {
        return c.entity == "audioItem:" + item && c.field == "gain";
    }));
}

TEST_CASE("Combination combines patterns, lanes, instrument assignment, tempo ramps and conflicts", "[unit]") {
    const auto devices = make_application_devices();
    const auto edit_app = [&](const Project& p, const std::string& records) {
        Session session(p, devices);
        std::istringstream batch("KJ-EDIT 1\n" + records);
        return *session.commit(session.snapshot().revision, read_batch(batch)).state.project;
    };

    // 1. Pattern rename/resize, lane add/rename/bind/remove, and pattern container conflict.
    {
        auto b = edit_app(base(), "tracks.add \"Drums\"\npatterns.add \"Verse\" 1920\n");
        const auto pat = std::to_string(b.patterns[0].id.value);
        const auto t1 = std::to_string(b.tracks[0].id.value), t2 = std::to_string(b.tracks[1].id.value);
        b = edit_app(b, "pattern-lanes.add " + pat + " " + t1 + " \"Main\" 0\n");
        const auto lane = std::to_string(b.patterns[0].lanes[0].id.value);

        const auto theirs = edit_app(b,
            "patterns.rename " + pat + " \"Chorus\"\n"
            "patterns.resize " + pat + " 3840\n"
            "pattern-lanes.rename " + pat + " " + lane + " \"Lead\"\n"
            "pattern-lanes.bind-track " + pat + " " + lane + " " + t2 + "\n"
            "pattern-lanes.add " + pat + " " + t1 + " \"Sub\" 0\n");
        const auto plan = combine_projects(b, b, theirs, {}, devices);
        INFO(plan_text(plan));
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        const auto merged = apply_plan(b, plan, devices);
        CHECK(merged.patterns[0].name == "Chorus");
        CHECK(merged.patterns[0].length.value == 3840);
        REQUIRE(merged.patterns[0].lanes.size() == 2);
        CHECK(merged.patterns[0].lanes[0].name == "Lead");
        CHECK(merged.patterns[0].lanes[0].track == b.tracks[1].id);
        CHECK(merged.patterns[0].lanes[1].name == "Sub");

        // Removing a pattern whose lane ours edited conflicts.
        const auto ours_lane = edit_app(b, "pattern-lanes.rename " + pat + " " + lane + " \"Mine\"\n");
        const auto theirs_rm = edit_app(b, "patterns.remove " + pat + "\n");
        const auto conflict = combine_projects(b, ours_lane, theirs_rm, {}, devices);
        REQUIRE(conflict.conflicts.size() == 1);
        CHECK(conflict.conflicts[0].entity == "pattern:" + pat);
        CHECK(conflict.conflicts[0].field == "patternLane:" + lane);
    }

    // 2. Instrument assignment and competing instrument type conflict.
    {
        const auto b = base();
        const auto track = std::to_string(first_track(b));
        const auto theirs = edit_app(b, "devices.assign-instrument " + track + " \"kj.poly-synth\"\n"
                                        "devices.set-parameter " + track + " \"attack\" \"i:50\"\n");
        const auto plan = combine_projects(b, b, theirs, {}, devices);
        INFO(plan_text(plan));
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        const auto merged = apply_plan(b, plan, devices);
        CHECK(merged.tracks[0].instrument.type == "kj.poly-synth");
        CHECK(diff_projects(merged, theirs).changes.empty());

        const auto ours = edit_app(b, "devices.assign-instrument " + track + " \"kj.sampler\"\n");
        const auto conflict = combine_projects(b, ours, theirs, {}, devices);
        CHECK(std::ranges::any_of(conflict.conflicts, [&](const CombineConflict& c) {
            return c.entity == "track:" + track && c.field == "instrument.type";
        }));

        // ADR-048: clearing the instrument, on an existing track and on one that theirs added, and restoring one.
        const auto silent = edit_app(b, "devices.remove-instrument " + track + "\ntracks.add \"Audio\"\n");
        const auto cleared = edit_app(silent, "devices.remove-instrument " + std::to_string(silent.tracks.back().id.value) + "\n");
        const auto clear_plan = combine_projects(b, b, cleared, {}, devices);
        INFO(plan_text(clear_plan));
        CHECK(clear_plan.conflicts.empty());
        CHECK(clear_plan.unsupported.empty());
        const auto cleared_merge = apply_plan(b, clear_plan, devices);
        CHECK(audio_only(cleared_merge.tracks.front().instrument));
        CHECK(audio_only(cleared_merge.tracks.back().instrument));
        const auto restored = edit_app(cleared, "devices.assign-instrument " + track + " \"kj.poly-synth\"\n");
        const auto restore_plan = combine_projects(cleared, cleared, restored, {}, devices);
        CHECK(restore_plan.unsupported.empty());
        CHECK(diff_projects(apply_plan(cleared, restore_plan, devices), restored).changes.empty());
    }

    // 3. Tempo ramps and competing ramp conflict.
    {
        auto b = edit_app(base(), "tempo.add-point 3840 140000\n");
        const auto tp0 = std::to_string(b.tempos[0].id.value);
        const auto theirs = edit_app(b, "tempo.set-ramp " + tp0 + " 1\ntempo.add-point 7680 100000\n");
        const auto tp_new = std::to_string(theirs.tempos.back().id.value);
        const auto theirs_ramped = edit_app(theirs, "tempo.set-ramp " + tp_new + " 1\n");
        const auto plan = combine_projects(b, b, theirs_ramped, {}, devices);
        INFO(plan_text(plan));
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        const auto merged = apply_plan(b, plan, devices);
        REQUIRE(merged.tempos.size() == 3);
        CHECK(merged.tempos[0].ramp);
        CHECK(merged.tempos[2].ramp);

        // Both sides toggle ramp differently from a ramped base? Here base has ramp=false, ours sets ramp=true
        // while theirs sets milliBpm & ramp=true (equal ramp converges); test opposing ramp from base=false vs
        // base with 2 points where ours edits ramp=true on tp1 and theirs edits ramp=false -> flip from ramped base.
        const auto ramped_base = edit_app(b, "tempo.set-ramp " + tp0 + " 1\n");
        const auto ours_off = edit_app(ramped_base, "tempo.set-ramp " + tp0 + " 0\n");
        const auto theirs_bpm = edit_app(ramped_base, "tempo.edit-point " + tp0 + " 130000\n");
        const auto ok = combine_projects(ramped_base, ours_off, theirs_bpm, {}, devices);
        CHECK(ok.conflicts.empty());
        // True conflict: base=120k stepped, ours removes tp1 while theirs ramps tp1.
        const auto tp1 = std::to_string(b.tempos[1].id.value);
        const auto ours_rm = edit_app(b, "tempo.remove-point " + tp1 + "\n");
        const auto theirs_ramp1 = edit_app(b, "tempo.set-ramp " + tp1 + " 1\n");
        const auto conflict = combine_projects(b, ours_rm, theirs_ramp1, {}, devices);
        REQUIRE(conflict.conflicts.size() == 1);
        CHECK(conflict.conflicts[0].entity == "tempo:" + tp1);
        // Taking theirs restores the removed tempo point with its ramp flag.
        const std::vector<std::string> take{"tempo:" + tp1};
        const auto restored = combine_projects(b, ours_rm, theirs_ramp1, take, devices);
        CHECK(restored.conflicts.empty());
        CHECK(restored.unsupported.empty());
        const auto restored_proj = apply_plan(ours_rm, restored, devices);
        REQUIRE(restored_proj.tempos.size() == 2);
        CHECK(restored_proj.tempos[1].ramp);
    }
}

namespace {

std::map<std::string, std::map<std::string, std::string>> entities(const Project& project) {
    std::map<std::string, std::map<std::string, std::string>> result;
    for (auto& entity : project_entities(project)) {
        auto& fields = result[entity.key];
        for (auto& field : entity.fields)
            if (field.name != "position") fields.emplace(std::move(field.name), std::move(field.value));
    }
    return result;
}

Project normalized(Project project, const DeviceCatalog& devices) {
    const auto norm = [&](DeviceState& s, bool fx) {
        if (fx ? devices.processor_effect(s.type) != nullptr : devices.resolve(s) != nullptr)
            s = fx ? devices.effective_effect(s) : devices.effective(s);
    };
    for (auto& t : project.tracks) {
        norm(t.instrument, false);
        for (auto& ins : t.inserts)
            if (ins.state == DeviceState{} && devices.processor_effect(ins.type)) ins.state = devices.effect_defaults(ins.type);
            else norm(ins.state, true);
    }
    for (auto& g : project.groups)
        for (auto& ins : g.inserts)
            if (ins.state == DeviceState{} && devices.processor_effect(ins.type)) ins.state = devices.effect_defaults(ins.type);
            else norm(ins.state, true);
    for (auto& ins : project.master_inserts)
        if (ins.state == DeviceState{} && devices.processor_effect(ins.type)) ins.state = devices.effect_defaults(ins.type);
        else norm(ins.state, true);
    return project;
}

// Remap created entity IDs in `theirs` according to `plan.created` so diff_projects can compare directly.
Project remap_created(Project project, const std::vector<std::pair<std::string, std::string>>& created) {
    std::map<std::string, std::uint64_t> by_kind_id;
    std::map<std::string, std::uint64_t> slots;
    const auto tail_id = [](const std::string& k) { return std::stoull(k.substr(k.rfind(':') + 1)); };
    for (const auto& [from, to] : created) {
        if (from.find("/slot:") != std::string::npos) slots[from] = tail_id(to);
        else by_kind_id[from] = tail_id(to);
    }
    const auto map_id = [&](const char* kind, std::uint64_t id) {
        const auto it = by_kind_id.find(std::string(kind) + ':' + std::to_string(id));
        return it == by_kind_id.end() ? id : it->second;
    };
    const auto map_chain = [&](const std::string& old_owner, std::vector<Insert>& chain, std::vector<Automation>& autos) {
        std::map<std::uint64_t, std::uint64_t> local_slots;
        for (auto& ins : chain) {
            const auto it = slots.find(old_owner + "/slot:" + std::to_string(ins.id.value));
            if (it != slots.end()) {
                local_slots[ins.id.value] = it->second;
                ins.id.value = it->second;
            }
        }
        for (auto& lane : autos)
            if (const auto it = local_slots.find(lane.slot.value); it != local_slots.end()) lane.slot.value = it->second;
    };
    for (auto& t : project.tempos) t.id.value = map_id("tempo", t.id.value);
    for (auto& m : project.meters) m.id.value = map_id("meter", m.id.value);
    for (auto& s : project.sources) {
        s.id.value = map_id("source", s.id.value);
        for (auto& n : s.notes) n.id.value = map_id("note", n.id.value);
    }
    for (auto& g : project.groups) {
        const auto old_owner = "group:" + std::to_string(g.id.value);
        g.id.value = map_id("group", g.id.value);
        map_chain(old_owner, g.inserts, g.automation);
    }
    for (auto& t : project.tracks) {
        const auto old_owner = "track:" + std::to_string(t.id.value);
        t.id.value = map_id("track", t.id.value);
        if (t.parent.value) t.parent.value = map_id("track", t.parent.value);
        if (t.output.value) t.output.value = map_id("group", t.output.value);
        for (auto& send : t.sends) send.destination.value = map_id("group", send.destination.value);
        for (auto& c : t.clips) {
            c.id.value = map_id("clip", c.id.value);
            c.source.value = map_id("source", c.source.value);
        }
        for (auto& r : t.regions) r.id.value = map_id("audioItem", r.id.value);
        map_chain(old_owner, t.inserts, t.automation);
    }
    map_chain("master", project.master_inserts, project.master_automation);
    for (auto& p : project.patterns) {
        p.id.value = map_id("pattern", p.id.value);
        for (auto& l : p.lanes) {
            l.id.value = map_id("patternLane", l.id.value);
            l.track.value = map_id("track", l.track.value);
            if (l.source.value) l.source.value = map_id("source", l.source.value);
        }
    }
    for (auto& pp : project.pattern_placements) {
        pp.id.value = map_id("patternPlacement", pp.id.value);
        pp.pattern.value = map_id("pattern", pp.pattern.value);
    }
    return project;
}

// Applies random edits one record at a time, keeping those that validate.
Project scramble(Project project, std::mt19937& random, const DeviceCatalog& devices) {
    const auto pick = [&](const auto& list) { return list[random() % list.size()]; };
    for (int edit = 0; edit < 10; ++edit) {
        std::vector<std::string> tracks, sources, notes, clips, patterns, placements, tempos, assets, regions, groups, sends;
        std::vector<std::pair<std::string, std::string>> inserts, lanes;
        for (const auto& t : project.tracks) {
            const auto tid = std::to_string(t.id.value);
            tracks.push_back(tid);
            for (const auto& c : t.clips) clips.push_back(std::to_string(c.id.value));
            for (const auto& r : t.regions) regions.push_back(std::to_string(r.id.value));
            for (const auto& ins : t.inserts) inserts.emplace_back(tid, std::to_string(ins.id.value));
            for (const auto& send : t.sends) sends.push_back(std::to_string(send.id.value));
        }
        for (const auto& g : project.groups) groups.push_back(std::to_string(g.id.value));
        for (const auto& ins : project.master_inserts) inserts.emplace_back("0", std::to_string(ins.id.value));
        for (const auto& source : project.sources) {
            sources.push_back(std::to_string(source.id.value));
            for (const auto& n : source.notes) notes.push_back(std::to_string(n.id.value));
        }
        for (const auto& p : project.patterns) {
            const auto pid = std::to_string(p.id.value);
            patterns.push_back(pid);
            for (const auto& l : p.lanes) lanes.emplace_back(pid, std::to_string(l.id.value));
        }
        for (const auto& pp : project.pattern_placements) placements.push_back(std::to_string(pp.id.value));
        for (const auto& tp : project.tempos) tempos.push_back(std::to_string(tp.id.value));
        for (const auto& a : project.assets) assets.push_back(std::to_string(a.id.value));

        const auto tick = [&] { return std::to_string(random() % 8 * 240); };
        const auto note = [&] { return tick() + " 240 " + std::to_string(40 + random() % 40) + " " + std::to_string(1 + random() % 127); };
        std::string record;
        switch (random() % 32) {
        case 0: record = "tracks.add \"R" + std::to_string(edit) + "\""; break;
        case 1: if (!tracks.empty()) record = "tracks.remove " + pick(tracks); break;
        case 2: if (!tracks.empty()) record = "tracks.set-gain " + pick(tracks) + " -" + std::to_string(random() % 600); break;
        case 3: if (!tracks.empty()) record = "tracks.rename " + pick(tracks) + " \"N" + std::to_string(random() % 9) + "\""; break;
        case 4: if (tracks.size() >= 2) record = "tracks.move " + pick(tracks) + " 0 " + std::to_string(random() % tracks.size()); break;
        case 5: if (!sources.empty()) record = "sources.add-note " + pick(sources) + " " + note(); break;
        case 6: if (!notes.empty()) record = "midi.edit-note " + pick(notes) + " " + note(); break;
        case 7: if (!notes.empty()) record = "midi.remove-note " + pick(notes); break;
        case 8: if (!sources.empty() && !tracks.empty()) record = "clips.place-source " + pick(sources) + " " + pick(tracks) + " \"C\" " + tick(); break;
        case 9: if (!clips.empty()) record = "clips.remove " + pick(clips); break;
        case 10: if (!clips.empty() && !tracks.empty()) record = "clips.move " + pick(clips) + " " + pick(tracks) + " " + tick(); break;
        case 11: if (!sources.empty()) record = "sources.remove " + pick(sources); break;
        case 12: if (!tracks.empty()) record = "inserts.add " + pick(tracks) + " \"kj.delay\" 0"; break;
        case 13: if (!inserts.empty()) { const auto& [ch, sl] = pick(inserts); record = "inserts.bypass " + ch + " " + sl + " " + std::to_string(random() % 2); } break;
        case 14: if (!inserts.empty()) { const auto& [ch, sl] = pick(inserts); record = "inserts.remove " + ch + " " + sl; } break;
        case 15: if (!inserts.empty()) { const auto& [ch, sl] = pick(inserts); record = "inserts.move " + ch + " " + sl + " 0"; } break;
        case 16: record = "patterns.add \"P" + std::to_string(edit) + "\" 1920"; break;
        case 17: if (!patterns.empty()) record = "patterns.rename " + pick(patterns) + " \"PR" + std::to_string(random() % 9) + "\""; break;
        case 18: if (!patterns.empty()) record = "patterns.resize " + pick(patterns) + " " + std::to_string(960 * (1 + random() % 4)); break;
        case 19: if (!patterns.empty() && !tracks.empty()) record = "pattern-lanes.add " + pick(patterns) + " " + pick(tracks) + " \"L" + std::to_string(edit) + "\" 0"; break;
        case 20: if (!lanes.empty() && !tracks.empty()) { const auto& [p, l] = pick(lanes); record = "pattern-lanes.bind-track " + p + " " + l + " " + pick(tracks); } break;
        case 21: if (!lanes.empty()) { const auto& [p, l] = pick(lanes); record = "pattern-lanes.reorder " + p + " " + l + " 0"; } break;
        case 22: if (!patterns.empty()) record = "pattern-placements.add " + pick(patterns) + " " + tick(); break;
        case 23: if (!tracks.empty()) {
            const auto track = pick(tracks);
            const auto choice = random() % 3;
            record = choice == 2 ? "devices.remove-instrument " + track
                                 : "devices.assign-instrument " + track + (choice ? " \"kj.poly-synth\"" : " \"kj.reference-sine\"");
        }
        break;
        case 24: if (!tempos.empty()) record = "tempo.set-ramp " + pick(tempos) + " " + std::to_string(random() % 2); break;
        case 25: record = "groups.add \"G" + std::to_string(edit) + "\""; break;
        case 26:
        case 27: if (!tracks.empty() && !groups.empty()) record = "routing.add-send " + pick(tracks) + " " + pick(groups) + " -" + std::to_string(random() % 600) + " " + std::to_string(random() % 2); break;
        case 28: if (!sends.empty()) record = "routing.set-send-gain " + pick(sends) + " -" + std::to_string(random() % 600); break;
        case 29: if (!sends.empty() && !groups.empty()) record = "routing.set-send-destination " + pick(sends) + " " + pick(groups); break;
        case 30: if (!sends.empty()) record = random() % 2 ? "routing.set-send-enabled " + pick(sends) + " 0" : "routing.remove-send " + pick(sends); break;
        default:
            if (!assets.empty() && !tracks.empty()) {
                if (regions.empty() || random() % 2 == 0)
                    record = "audio-regions.add " + pick(tracks) + " " + pick(assets) + " " + tick() + " 0 2000";
                else
                    record = "audio-regions.set-fades " + pick(regions) + " " + std::to_string(random() % 200) + " " + std::to_string(random() % 200);
            }
            break;
        }
        if (record.empty()) continue;
        try {
            Session session(project, devices);
            std::istringstream batch("KJ-EDIT 1\n" + record + "\n");
            project = *session.commit(session.snapshot().revision, read_batch(batch)).state.project;
        } catch (const Error&) {
        }
    }
    return project;
}

} // namespace

TEST_CASE("Combination keeps every entity of ours that theirs left alone", "[unit]") {
    const auto devices = make_application_devices();
    for (const auto* fixture : {"evening-study.kj", "copper-coast.kj", "harbor-signals.kj", "lantern-crossing.kj"}) {
        const auto base_project = load_project(std::filesystem::path(KJ_TEST_FIXTURES) / fixture);
        for (unsigned seed = 0; seed < 40; ++seed) {
            std::mt19937 random(seed);
            const auto ours = scramble(base_project, random, devices), theirs = scramble(base_project, random, devices);
            const auto plan = combine_projects(base_project, ours, theirs, {}, devices);
            const auto merged = apply_plan(ours, plan, devices);
            const auto before = entities(base_project), mine = entities(ours), others = entities(theirs),
                       after = entities(merged);
            for (const auto& [key, fields] : mine) {
                const auto in_base = before.find(key), in_theirs = others.find(key);
                const bool untouched = in_base == before.end() || (in_theirs != others.end() && in_theirs->second == in_base->second);
                INFO(std::string(fixture) << " seed " << seed << ' ' << key << '\n' << plan_text(plan));
                if (untouched) CHECK(after.contains(key));
            }
        }
    }
}

TEST_CASE("Combination reproduces theirs when ours equals base", "[unit]") {
    const auto devices = make_application_devices();
    std::vector<std::pair<std::string, Project>> bases;
    for (const auto* fixture : {"evening-study.kj", "copper-coast.kj", "harbor-signals.kj", "lantern-crossing.kj"})
        bases.emplace_back(fixture, load_project(std::filesystem::path(KJ_TEST_FIXTURES) / fixture));
    {
        Session s(Project{"AudioBase", 120'000, 1, {}}, devices);
        const auto wav = synthetic_wav(8000, 3);
        const auto st = s.commit(0, std::array<Command, 3>{AdmitAudioAsset{"Loop", wav}, AddTrack{"Audio"}, AddTrack{"Keys"}});
        bases.emplace_back("synthetic-audio", *st.state.project);
    }
    for (const auto& [label, base_project] : bases) {
        for (unsigned seed = 0; seed < 25; ++seed) {
            std::mt19937 random(1000 + seed);
            const auto theirs = scramble(base_project, random, devices);
            const auto plan = combine_projects(base_project, base_project, theirs, {}, devices);
            INFO(label << " seed " << seed << '\n' << plan_text(plan));
            CHECK(plan.conflicts.empty());
            CHECK(plan.unsupported.empty());
            const auto combined = apply_plan(base_project, plan, devices);
            const auto remapped = remap_created(theirs, plan.created);
            const auto diff = diff_projects(normalized(combined, devices), normalized(remapped, devices));
            if (!diff.changes.empty()) {
                std::ostringstream out;
                write_project_diff(out, diff);
                INFO(out.str());
            }
            CHECK(diff.changes.empty());
        }
    }
}
