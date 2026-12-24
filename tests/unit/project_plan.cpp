#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/project_plan.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <sstream>

namespace {
using namespace kj;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}

Project edited(const Project& project, const std::string& records) {
    Session session(project, devices());
    std::istringstream batch("KJ-EDIT 1\n" + records);
    const auto commands = read_batch(batch);
    return *session.commit(session.snapshot().revision, commands).state.project;
}

Project empty() {
    Project project;
    project.name = "Plan";
    return project;
}

ProjectPlan plan(const Project& project, const std::string& document) { return plan_project(project, document, devices()); }

Project applied(const Project& project, const ProjectPlan& plan) {
    const auto commands = plan_commands(plan);
    if (commands.empty()) return project;
    Session session(project, devices());
    return *session.commit(session.snapshot().revision, commands).state.project;
}

std::vector<std::string> operations(const ProjectPlan& plan) {
    std::vector<std::string> names;
    for (const auto& step : plan.steps) names.push_back(step.operation);
    return names;
}

std::string refusal(const Project& project, const std::string& document) {
    try {
        (void)plan(project, document);
    } catch (const Error& error) {
        return error.what();
    }
    return {};
}

NamedBatch named(const Project& project, const std::string& records) {
    const Session session(project, devices());
    return read_named_batch("KJ-EDIT 1\n" + records, [&](std::span<const Command> part) {
        return session.preview(session.snapshot().revision, part);
    });
}

const std::string mix = R"({
  "groups": [{"as": "$drums", "name": "Drums", "gain": -200, "inserts": [{"type": "kj.compressor", "parameters": {"threshold": "-18db"}}]}],
  "tracks": [
    {"as": "$snare", "name": "Snare", "parent": "$kit", "output": "$drums"},
    {"as": "$kit", "name": "Kit", "output": "Drums", "gain": -300, "pan": 100},
    {"as": "$lead", "name": "Lead", "instrument": {"type": "kj.poly-synth", "parameters": {"level": 250, "attack": 20}},
     "send": {"to": "$drums", "gain": -900},
     "inserts": [{"as": "$eq", "type": "kj.eq"},
                 {"type": "kj.compressor", "key": {"source": "$snare", "pre": true}}],
     "automation": [{"parameter": "gain", "points": [{"tick": 0, "value": -600}, {"tick": 3840, "value": 0, "curve": 40}]},
                    {"parameter": "instrument:level", "points": [{"tick": 0, "value": 100000}]}]}
  ],
  "master": {"gain": -100, "inserts": [{"type": "kj.limiter"}]}
})";

} // namespace

TEST_CASE("AGENT-002 describes a mix and reaches it with one edit", "[plan]") {
    const auto first = plan(empty(), mix);
    const auto result = applied(empty(), first);
    REQUIRE(result.tracks.size() == 3);
    const auto track = [&](const char* name) { return *std::ranges::find(result.tracks, name, &Track::name); };
    const auto kit = track("Kit"), snare = track("Snare"), lead = track("Lead");
    REQUIRE(result.groups.size() == 1);
    CHECK(snare.parent == kit.id);
    CHECK(snare.output == result.groups[0].id);
    CHECK(kit.output == result.groups[0].id);
    CHECK(lead.instrument.type == "kj.poly-synth");
    CHECK(std::get<std::int32_t>(*device_value(lead.instrument, "level")) == 250);
    REQUIRE(lead.sends.size() == 1);
    CHECK(lead.sends[0].destination == result.groups[0].id);
    REQUIRE(lead.inserts.size() == 2);
    CHECK(lead.inserts[1].key == InsertKey{snare.id.value, true});
    CHECK(lead.automation.size() == 2);
    CHECK(std::get<double>(*device_value(result.groups[0].inserts[0].state, "threshold")) == -18);
    CHECK(result.master_inserts.size() == 1);
    CHECK(first.names.at("$lead") == lead.id.value);
    CHECK(first.names.at("$eq") == lead.inserts[0].id.value);
    CHECK(first.untouched.empty());

    SECTION("The same document changes nothing") { CHECK(operations(plan(result, mix)).empty()); }
    SECTION("One changed parameter is one operation") {
        auto louder = mix;
        louder.replace(louder.find("-18db"), 5, "-12db");
        const auto change = plan(result, louder);
        CHECK(operations(change) == std::vector<std::string>{"inserts.set-parameter"});
        CHECK(change.steps[0].from == "groups[0].inserts[0].parameters");
    }
    SECTION("Field values have the shape of a transaction") {
        std::ostringstream out;
        write_project_plan(out, first);
        CHECK(out.str().find(R"("name":"inserts.set-key")") != std::string::npos);
        CHECK(out.str().find(R"("points":[{"tick":0,"value":-600},{"tick":3840,"value":0,"curve":40}])") != std::string::npos);
        CHECK(out.str().find(R"("$lead":")" + std::to_string(lead.id.value) + '"') != std::string::npos);
    }
}

TEST_CASE("AGENT-002 leaves alone what a document does not mention", "[plan]") {
    const auto project = edited(empty(), "tracks.add \"Bass\"\ntracks.add \"Lead\"\ngroups.add \"Bus\"\n"
                                         "inserts.add 1 \"kj.eq\" 0\ninserts.add 0 \"kj.compressor\" 0\ninserts.add 0 \"kj.compressor\" 0\n"
                                         "tracks.set-gain 1 -300\n");
    const auto same = plan(project, R"({"tracks": [{"name": "Bass", "inserts": []}], "master": {"inserts": [{"type": "kj.compressor"}]}})");
    CHECK(same.steps.empty());
    // The duplicate compressor of the report stays, but the plan shows it.
    REQUIRE(same.untouched.size() == 4);
    CHECK(same.untouched[0].kind == "insert");
    CHECK(same.untouched[0].channel == 0);
    CHECK(same.untouched[0].id == project.master_inserts[1].id.value);
    CHECK(same.untouched[1].channel == 1);
    CHECK(same.untouched[2].name == "Lead");
    CHECK(same.untouched[3].kind == "group");

    SECTION("Removal is explicit and repeats without effect") {
        const std::string document = R"({"tracks": [{"name": "Lead", "remove": true}], "groups": [{"name": "Bus", "remove": true}],
            "master": {"inserts": [{"type": "kj.compressor"}, {"type": "kj.compressor", "remove": true}]}})";
        const auto removal = plan(project, document);
        CHECK(operations(removal) == std::vector<std::string>{"inserts.remove", "tracks.remove", "groups.remove"});
        const auto result = applied(project, removal);
        CHECK(result.master_inserts == std::vector{project.master_inserts[0]});
        CHECK(result.tracks.size() == 1);
        CHECK(plan(result, document).steps.empty());
    }
    SECTION("An ID renames a track") {
        const auto rename = plan(project, R"({"tracks": [{"id": "1", "name": "Sub"}]})");
        CHECK(operations(rename) == std::vector<std::string>{"tracks.rename"});
    }
}

TEST_CASE("AGENT-002 puts inserts in the order of the document", "[plan]") {
    const auto project = edited(empty(), "tracks.add \"Bass\"\ninserts.add 1 \"kj.compressor\" 0\ninserts.add 1 \"kj.delay\" 0\n");
    const auto change = plan(project, R"({"tracks": [{"name": "Bass", "inserts": [{"type": "kj.eq"}, {"type": "kj.compressor"}]}]})");
    CHECK(operations(change) == std::vector<std::string>{"inserts.add", "inserts.move"});
    const auto result = applied(project, change);
    std::vector<std::string> types;
    for (const auto& insert : result.tracks[0].inserts) types.push_back(insert.type);
    CHECK(std::ranges::find(types, "kj.eq") < std::ranges::find(types, "kj.compressor"));
    CHECK(types.size() == 3);
    CHECK(plan(result, R"({"tracks": [{"name": "Bass", "inserts": [{"type": "kj.eq"}, {"type": "kj.compressor"}]}]})").steps.empty());
}

TEST_CASE("AGENT-002 splits long lanes into records", "[plan]") {
    std::string points;
    for (int i = 0; i < 1000; ++i)
        points += (i ? "," : "") + std::string("{\"tick\":") + std::to_string(i * 120) + ",\"value\":" + std::to_string(-(i % 600)) + '}';
    const auto document = R"({"tracks": [{"name": "Pad", "automation": [{"parameter": "gain", "points": [)" + points + "]}]}]}";
    const auto lane = plan(empty(), document);
    REQUIRE(lane.steps.size() > 3);
    CHECK(lane.steps[1].operation == "automation.set");
    CHECK(lane.steps.back().operation == "automation.add-points");
    const auto result = applied(empty(), lane);
    CHECK(result.tracks[0].automation[0].points.size() == 1000);
    CHECK(plan(result, document).steps.empty());
    const auto cleared = plan(result, R"({"tracks": [{"name": "Pad", "automation": [{"parameter": "gain", "points": []}]}]})");
    CHECK(applied(result, cleared).tracks[0].automation.empty());
}

TEST_CASE("AGENT-002 names the place of a mistake", "[plan]") {
    const auto project = edited(empty(), "tracks.add \"Twin\"\ntracks.add \"Twin\"\n");
    const auto says = [&](const std::string& document, const std::string& text) {
        const auto message = refusal(project, document);
        INFO(message);
        CHECK(message.find(text) != std::string::npos);
    };
    says(R"({"tracks": [{"name": "Twin"}]})", "tracks[0].name: Several entities are named \"Twin\"");
    says(R"({"tracks": [{"name": "A", "volume": 3}]})", "tracks[0]: Unknown field \"volume\", expected as, id");
    says(R"({"tracks": [{"name": "A", "output": "$bus"}]})", "tracks[0].output: Unknown name $bus");
    says(R"({"tracks": [{"name": "A", "parent": "$a", "as": "$a"}]})", "tracks[0].parent: The parent track does not exist");
    says(R"({"tracks": [{"name": "A"}, {"name": "A"}]})", "tracks[1].name: Two entries describe the same name");
    says(R"({"tracks": [{"id": "77"}]})", "tracks[0].id: Unknown ID");
    says(R"({"tracks": [{"name": "A", "inserts": [{"type": "kj.eq", "parameters": {"nope": 1}}]}]})", "tracks[0].inserts[0].parameters.nope");
    says(R"({"tracks": [{"name": "A", "inserts": [{"type": "kj.compressor", "parameters": {"threshold": 400}}]}]})", "parameters.threshold");
    says(R"({"tracks": [{"name": "A", "gain": 1.5}]})", "tracks[0].gain: Expected an integer");
    says(R"({"tracks": [{"name": "A",}]})", "JSON byte 25: Expected a quoted field name");
    says("{} {}", "Unexpected text after the document");
    says(std::string(max_plan_document_bytes + 1, ' '), "exceeds 64 KiB");
    says(std::string(200, '['), "Too many nested values");
}

TEST_CASE("AGENT-002 reads escaped names", "[plan]") {
    const auto result = applied(empty(), plan(empty(), R"({"tracks": [{"name": "Caff\u00e8 \"\ud83c\udfb9\" \\ 1"}]})"));
    CHECK(result.tracks[0].name == "Caff\xC3\xA8 \"\xF0\x9F\x8E\xB9\" \\ 1");
}

TEST_CASE("AGENT-002 names what a batch creates", "[plan]") {
    const auto batch = named(empty(), "$lead = tracks.add \"Say $lead\"\n"
                                      "$riff = clips.add $lead \"Riff\" 0 3840\n"
                                      "$notes = sources.add-notes $riff 0,480,60,100;480,480,64,100\n"
                                      "sources.move-notes $riff 0 12 $notes\n"
                                      "clips.move $riff $lead 960\n");
    Session session(empty(), devices());
    const auto result = *session.commit(session.snapshot().revision, batch.commands).state.project;
    REQUIRE(result.tracks.size() == 1);
    CHECK(result.tracks[0].name == "Say $lead");
    CHECK(result.tracks[0].clips[0].start.value == 960);
    CHECK(result.sources[0].notes[1].data.pitch == 76);
    CHECK(batch.names.at("$lead") == result.tracks[0].id.value);
    CHECK(batch.names.at("$riff") == result.tracks[0].clips[0].id.value);

    const auto refused = [&](const std::string& records) {
        try { (void)named(empty(), records); } catch (const Error& error) { return std::string(error.what()); }
        return std::string{};
    };
    CHECK(refused("tracks.rename $lead \"A\"\n") == "command 0: Unknown name $lead");
    CHECK(refused("$a = tracks.add \"A\"\n$a = tracks.add \"B\"\n") == "command 1: The name $a is already used");
    CHECK(refused("$a = tracks.add \"A\"\nsources.rename $a \"B\"\n") == "command 1: $a does not name a source");
    CHECK(refused("$a = master.set-gain -100\n") == "command 0: This operation creates nothing to name $a");
    CHECK(refused("$a = tracks.add \"A\"\n$b = clips.add 99 \"B\" 0 960\n").find("command 1 (clips.add)") == 0);
    CHECK_FALSE(batch_uses_names("KJ-EDIT 1\ntracks.add \"$5, or \\\" $6\"\n"));
    CHECK(batch_uses_names("KJ-EDIT 1\nmidi.move-notes 1 0 1 4,$a\n"));
}
