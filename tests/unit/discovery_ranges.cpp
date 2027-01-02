// Every range that discovery publishes is compared with what the operation accepts (#185): one past either end is
// refused, and both ends pass the field check. A field that falls into the entity ID rule by mistake fails here.
#include "project_fixture.hpp"

#include <kj/queries.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <charconv>
#include <limits>
#include <optional>
#include <vector>

namespace {
using namespace kj;
using namespace kj::test;

struct Range { std::string name, type; std::optional<std::int64_t> minimum, maximum; };
struct Published { std::string name; std::vector<Range> fields; };

std::optional<std::int64_t> number_after(std::string_view text, std::string_view key) {
    const auto at = text.find(key);
    if (at == std::string_view::npos) return {};
    std::int64_t value{};
    const auto first = text.data() + at + key.size();
    REQUIRE(std::from_chars(first, text.data() + text.size(), value).ec == std::errc{});
    return value;
}

std::vector<Published> published_operations(const DeviceCatalog& devices) {
    std::ostringstream out;
    write_discovery(out, devices, Discovery::routing);
    std::vector<Published> result;
    std::istringstream lines(out.str());
    for (std::string line; std::getline(lines, line);) {
        constexpr std::string_view opening = "  {\"name\":\"", field = "{\"name\":\"";
        if (!line.starts_with(opening)) continue;
        auto& operation = result.emplace_back();
        operation.name = line.substr(opening.size(), line.find('"', opening.size()) - opening.size());
        const auto fields = line.find("\"fields\":[");
        REQUIRE(fields != std::string::npos);
        for (auto at = line.find(field, fields); at != std::string::npos;) {
            const auto next = line.find(field, at + 1);
            const auto text = std::string_view(line).substr(at, next == std::string::npos ? next : next - at);
            const auto name = text.substr(field.size(), text.find('"', field.size()) - field.size());
            constexpr std::string_view type = "\"type\":\"";
            const auto start = text.find(type) + type.size();
            operation.fields.push_back({std::string(name), std::string(text.substr(start, text.find('"', start) - start)), number_after(text, "\"minimum\":"), number_after(text, "\"maximum\":")});
            at = next;
        }
    }
    return result;
}

// Where the ends are valid depends on what the project holds: which entities exist, how long the material is, which
// notes would move. Every other field takes both of its published ends in any project.
bool depends_on_project(std::string_view name, std::string_view type) {
    constexpr std::array material{"offset", "frames", "firstBeat", "fadeIn", "fadeOut", "snap", "position", "index", "times", "semitones", "slices", "first", "end", "firstSource", "endSource", "shiftFrames"};
    return type.ends_with("Id") || type == "tick" || std::ranges::find(material, name) != material.end();
}

TEST_CASE("Published ranges match what every operation accepts", "[contract][coverage]") {
    Fixture fixture;
    const auto operations = published_operations(fixture.devices);
    REQUIRE(operations.size() > 100);
    for (const auto& operation : operations) {
        INFO(operation.name);
        const auto sample = samples.find(operation.name);
        REQUIRE(sample != samples.end());
        const auto record = words(sample->second);
        const auto attempt = [&](std::size_t field, std::optional<std::int64_t> value) -> std::optional<Error> {
            const auto before = preparation.find(operation.name);
            std::string line = (before == preparation.end() ? "" : before->second + '\n') + operation.name;
            for (std::size_t i = 0; i < record.size(); ++i) line += ' ' + (value && i == field ? std::to_string(*value) : record[i]);
            try {
                static_cast<void>(fixture.session.preview(fixture.session.snapshot().revision, fixture.read(line)));
            } catch (const Error& error) { return error; }
            return {};
        };
        CHECK(record.size() == operation.fields.size());
        if (record.size() != operation.fields.size()) continue;
        const auto valid = attempt(0, {});
        INFO((valid ? valid->what() : ""));
        CHECK_FALSE(valid);
        if (valid) continue;
        for (std::size_t i = 0; i < record.size(); ++i) {
            const auto& [name, type, minimum, maximum] = operation.fields[i];
            INFO(name);
            REQUIRE(minimum.has_value() == maximum.has_value());
            if (!minimum) continue;
            CHECK(attempt(i, *minimum - 1).has_value());
            CHECK(attempt(i, *maximum + 1).has_value());
            if (depends_on_project(name, type)) continue;
            for (const auto end : {*minimum, *maximum}) {
                const auto error = attempt(i, end);
                INFO(end << ": " << (error ? error->what() : ""));
                CHECK_FALSE(error.has_value());
            }
        }
    }
}

template<class Call>
Error error_of(Call&& call) {
    try { call(); } catch (const Error& error) { return error; }
    FAIL("No error");
    throw std::logic_error("unreachable");
}

TEST_CASE("Every operation reads typed fields like a text record and declares what it creates", "[contract][coverage]") {
    Fixture fixture;
    const auto base = fixture.session.snapshot();
    for (const auto& operation : operation_list()) {
        INFO(operation.name);
        const auto sample = samples.find(std::string(operation.name));
        REQUIRE(sample != samples.end());
        const auto fields = typed_fields(operation.input, filled(fixture, sample->second));
        std::vector<Command> commands, text;
        if (const auto before = preparation.find(sample->first); before != preparation.end()) commands = fixture.read(before->second);
        text = commands;
        text.push_back(fixture.read(sample->first + ' ' + sample->second).front());

        Candidate candidate(base, fixture.devices, services_with_library());
        for (const auto& command : commands) candidate.apply(command);
        const auto created = candidate.apply(read_command(operation.name, fields));
        const auto expected = fixture.session.preview(base.revision, text);
        CHECK(candidate.result().state.project->operator==(*expected.state.project));
        CHECK(candidate.result().created == expected.created);

        // The declared kind and the IDs agree. A send level only creates the send when there is none.
        const auto& [entities, sources, timing, assets, missing_sounds] = created;
        CHECK(missing_sounds.empty());
        const bool any = !entities.empty() || !sources.empty() || !timing.empty() || !assets.empty();
        if (operation.name == "routing.send") CHECK((!any && operation.creates == "send")); // This track has one already.
        else if (operation.creates.empty()) CHECK_FALSE(any);
        else CHECK(main_created(operation.creates, created) != 0);

        auto extra = fields;
        extra.emplace_back("nonsense", Value{true});
        const auto unknown = error_of([&] { static_cast<void>(read_command(operation.name, extra)); });
        REQUIRE(unknown.fault);
        CHECK(unknown.fault->operation == std::string(operation.name));
        CHECK(unknown.fault->field == "nonsense");
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto missing = fields;
            missing.erase(missing.begin() + static_cast<std::ptrdiff_t>(i));
            auto wrong = fields;
            wrong[i].second = {ValueMap{{"unexpected", {true}}}};
            const auto declared = operation.input.find(fields[i].first + ':');
            const bool optional = operation.input.substr(declared, operation.input.find(' ', declared) - declared).ends_with('?');
            if (optional) CHECK_NOTHROW(read_command(operation.name, missing));
            for (const auto* bad : {&missing, &wrong}) {
                if (bad == &missing && optional) continue;
                if (bad != &missing && fields[i].first == "arguments") continue; // A table of arguments is valid here.
                const auto error = error_of([&] { static_cast<void>(read_command(operation.name, *bad)); });
                REQUIRE(error.fault);
                CHECK(error.fault->operation == std::string(operation.name));
                CHECK(error.fault->field == fields[i].first);
                CHECK_FALSE(error.fault->expected.empty());
                CHECK(std::string_view(error.what()).ends_with(error.fault->expected));
            }
        }
    }
}

TEST_CASE("A candidate gives the project and the IDs of one batch", "[contract]") {
    Fixture fixture;
    const auto base = fixture.session.snapshot();
    Candidate candidate(base, fixture.devices, services_with_library());
    CHECK(candidate.result().state.revision == base.revision);
    std::size_t refused = 0;
    std::vector<std::uint64_t> entities;
    for (const auto& [name, sample] : samples) { // Later samples can refer to entities that earlier ones removed.
        INFO(name);
        const auto command = fixture.read(name + ' ' + sample).front();
        const auto before = candidate.project();
        const auto count = candidate.commands().size();
        std::vector<std::uint64_t> created;
        try {
            created = candidate.apply(command).entities;
            entities.insert(entities.end(), created.begin(), created.end());
        } catch (const Error&) {
            ++refused;
            CHECK(candidate.project() == before);
            CHECK(candidate.commands().size() == count);
            continue;
        }
        CHECK(candidate.commands().size() == count + 1);
        std::optional<EditResult> batch;
        try { batch = fixture.session.preview(base.revision, candidate.commands()); } catch (const Error&) {}
        if (batch) {
            CHECK(candidate.project() == *batch->state.project);
            CHECK_NOTHROW(candidate.check());
        } else {
            // A commit would refuse this state, so go on without the command.
            CHECK_THROWS_AS(candidate.check(), Error);
            const std::vector<Command> kept(candidate.commands().begin(), candidate.commands().end() - 1);
            entities.resize(entities.size() - created.size());
            candidate = Candidate(base, fixture.devices, services_with_library());
            for (const auto& earlier : kept) candidate.apply(earlier);
            CHECK(candidate.project() == before);
        }
    }
    CHECK(refused > 0);
    CHECK(candidate.commands().size() > 60);
    CHECK(*fixture.session.snapshot().project == *base.project); // The session never saw any of it.
    const auto expected = candidate.result();
    const auto committed = fixture.session.commit(base.revision, candidate.commands());
    CHECK(*committed.state.project == *expected.state.project);
    std::vector<std::uint64_t> ids;
    for (const auto& id : committed.created) ids.push_back(id);
    CHECK(ids == entities);
}

TEST_CASE("A candidate keeps the limits of its caller", "[contract]") {
    Session session{Project{"Limits", 120'000, 1, {}}};
    const auto add = [] { return read_command("tracks.add", {{"name", {std::string("Track")}}}); };
    Candidate commands(session.snapshot(), empty_device_catalog, no_media_services, {10, 2});
    commands.apply(add());
    commands.apply(add());
    CHECK(error_of([&] { commands.apply(add()); }).code == ErrorCode::limit);
    CHECK(commands.project().tracks.size() == 2);
    Candidate created(session.snapshot(), empty_device_catalog, no_media_services, {1, 10});
    created.apply(add());
    CHECK(error_of([&] { created.apply(add()); }).code == ErrorCode::limit);
    CHECK(created.project().tracks.size() == 1);
    // A transaction may be longer than a text batch when its caller says so.
    std::vector<Command> many(max_batch + 1, SetTempo{100'000});
    CHECK_THROWS_AS(session.preview(0, many), Error);
    CHECK_NOTHROW(session.preview(0, many, {many.size(), many.size()}));
}

TEST_CASE("Typed fields accept what a script naturally writes", "[contract]") {
    Fixture fixture;
    const auto number = [&](const char* name) { return Value{static_cast<std::uint64_t>(std::stoull(fixture.ids.at(name)))}; };
    const auto preview = [&](std::string_view name, const ValueMap& fields) {
        const std::array commands{read_command(name, fields)};
        return fixture.session.preview(fixture.session.snapshot().revision, commands).state.project;
    };
    const auto level = [&](Value value) {
        const auto project = preview("devices.set-parameter", {{"track", number("track")}, {"parameter", {std::string("level")}}, {"value", std::move(value)}});
        return std::get<double>(*device_value(project->tracks.front().instrument, "level"));
    };
    CHECK(level({std::int64_t{-3}}) == -3.0);
    CHECK(level({-3.0}) == -3.0);
    CHECK(level({std::string("-3dB")}) == -3.0);
    CHECK_THROWS_AS(level({true}), Error);
    CHECK_THROWS_AS(level({1000.0}), Error);
    CHECK_THROWS_AS(level({std::numeric_limits<double>::quiet_NaN()}), Error);

    // Rows by position, by name and as a query returns them, with whole floats from a division.
    const auto notes = [&](Value row) {
        return preview("midi.replace-notes", {{"clip", number("clip")}, {"notes", {ValueList{std::move(row)}}}})->sources.front().notes.front().data;
    };
    const NoteData expected{{120}, {240}, 60, 100};
    CHECK(notes({ValueList{{std::int64_t{120}}, {240.0}, {std::int64_t{60}}, {std::int64_t{100}}}}) == expected);
    CHECK(notes({ValueMap{{"id", {std::uint64_t{9}}}, {"velocity", {std::int64_t{100}}}, {"start", {120.0}}, {"duration", {std::int64_t{240}}}, {"pitch", {std::int64_t{60}}}}}) == expected);
    CHECK_THROWS_AS(notes({ValueList{{0.5}, {240.0}, {std::int64_t{60}}, {std::int64_t{100}}}}), Error);
    CHECK_THROWS_AS(notes({ValueList{{std::int64_t{0}}, {std::int64_t{240}}}}), Error);
    CHECK(preview("midi.replace-notes", {{"clip", number("clip")}, {"notes", {ValueMap{}}}})->sources.front().notes.empty()); // An empty Lua table has no kind.

    // The first ID of a split is the new clip, not a copied note.
    const auto split = read_command("clips.split", {{"clip", number("clip")}, {"at", {std::int64_t{600}}}});
    Candidate candidate(fixture.session.snapshot(), fixture.devices, services_with_library());
    const auto id = main_created("clip", candidate.apply(split));
    const auto& clips = candidate.project().tracks.front().clips;
    const auto found = std::ranges::find(clips, id, [](const auto& clip) { return clip.id.value; });
    REQUIRE(found != clips.end());
    CHECK(found->start.value == 600);

    // A device edited and removed in one batch, and a read between two edits that are only valid together.
    CHECK_NOTHROW(fixture.session.preview(fixture.session.snapshot().revision, fixture.read("devices.set-parameter {track} \"level\" \"f:-3\"\ndevices.remove-instrument {track}")));

    candidate.apply(fixture.read("inserts.add {track} \"kj.multiband\" 0").front());
    const auto slot = std::to_string(candidate.project().tracks.front().inserts.back().id.value);
    const auto edge = [&](const char* value) { candidate.apply(fixture.read("inserts.set-parameter {track} " + slot + ' ' + value).front()); };
    edge("\"b1-high\" \"f:50\"");
    edge("\"b1-low\" \"f:2000\"");
    CHECK(*device_value(candidate.project().tracks.front().inserts.back().state, "b1-low") == ParameterValue{2000.0});
    CHECK_THROWS_AS(candidate.check(), Error);
    edge("\"b1-high\" \"f:8000\"");
    CHECK_NOTHROW(candidate.check());

    const auto unknown = error_of([] { static_cast<void>(read_command("tracks.fly", {})); });
    CHECK(unknown.fault->operation == "tracks.fly");
}

TEST_CASE("Every project query answers with typed rows", "[contract][coverage]") {
    Fixture fixture;
    fixture.run("sources.set-control {source} \"cc1\" 0:64,120:70");
    fixture.run("devices.bind-audio {track} \"sample\" {asset}");
    fixture.run("inserts.set-key {track} {compressor} {other} 1");
    const auto& project = *fixture.session.snapshot().project;
    const auto number = [&](const char* name) { return Value{static_cast<std::uint64_t>(std::stoull(fixture.ids.at(name)))}; };
    const auto read = [&](std::string_view kind, const ValueMap& fields = {}) { return read_project(kind, project, fixture.devices, fields); };
    const auto text = [](const char* value) { return Value{std::string(value)}; };
    const std::map<std::string_view, ValueMap> given{
        {"clips", {{"track", number("track")}}}, {"connections", {{"track", number("track")}}}, {"variant_content", {{"part", number("part")}}}, {"variant_sound_content", {{"sound", number("sound")}}}, {"variant_sound_differences", {{"sound", number("sound")}}}, {"script_text", {{"script", number("script")}}}, {"script_results", {{"script", number("script")}}}, {"ordinary_clips", {{"track", number("track")}}}, {"notes", {{"clip", number("clip")}}},
        {"source_notes", {{"source", number("source")}}}, {"source_controls", {{"source", number("source")}}},
        {"pattern_lanes", {{"pattern", number("pattern")}}}, {"timing", {{"tick", {std::int64_t{960}}}}}, {"device_type", {{"type", text("kj.sampler")}}},
        {"instrument_from_item", {{"region", number("region")}, {"type", text("kj.sampler")}}},
        {"device_operation", {{"channel", number("track")}, {"slot", {std::int64_t{0}}}, {"operation", text("count-attacks")}, {"arguments", {ValueMap{}}}}},
        {"device_values", {{"channel", number("track")}, {"slot", {std::int64_t{0}}}}},
        {"device_value_for_text", {{"channel", number("track")}, {"slot", {std::int64_t{0}}}, {"parameter", text("level")}, {"text", text("-6 dB")}}},
        {"notes_outside_key", {{"track", number("track")}, {"key", text("A")}, {"scale", text("minor")}}},
    };
    for (const auto& query : project_queries()) {
        INFO(query.kind);
        const auto fields = given.contains(query.kind) ? given.at(query.kind) : ValueMap{};
        if (query.kind == "clips") { // A client that does not know patterns must not miss their clips.
            CHECK_THROWS_AS(read(query.kind, fields), Error);
            continue;
        }
        const auto answer = read(query.kind, fields);
        std::ostringstream json;
        write_client_json(json, answer);
        CHECK(json.str().size() > 2);
        if (const auto* rows = std::get_if<ValueList>(&answer.data)) {
            CHECK_FALSE(rows->empty());
            for (const auto& row : *rows)
                for (const auto& [name, value] : std::get<ValueMap>(row.data))
                    if (name == "id" || name.ends_with("Id")) CHECK(std::holds_alternative<std::uint64_t>(value.data));
        } else {
            CHECK(std::holds_alternative<ValueMap>(answer.data));
        }
        auto unknown = fields;
        unknown.emplace_back("nonsense", Value{true});
        const auto error = error_of([&] { static_cast<void>(read(query.kind, unknown)); });
        CHECK(error.fault->operation == std::string(query.kind));
        CHECK(error.fault->field == "nonsense");
        if (!fields.empty()) CHECK_THROWS_AS(read(query.kind), Error);
    }
    CHECK(read("notes", {{"parent", number("clip")}}) == read("notes", {{"clip", number("clip")}}));
    CHECK(std::get<ValueList>(read("automation", {{"channel", {std::int64_t{0}}}}).data).empty());
    CHECK_THROWS_AS(read("automation", {{"channel", {std::int64_t{99'999}}}}), Error);
    CHECK_THROWS_AS(read("nothing"), Error);
    const auto position = read("timing", {{"tick", {std::int64_t{960}}}});
    CHECK(std::get<std::int64_t>(find_value(std::get<ValueMap>(find_value(std::get<ValueMap>(position.data), "musicalPosition")->data), "beat")->data) >= 1);

    // What a query returns goes back into an operation as it is.
    const std::array copy{read_command("sources.replace-notes", {{"source", number("spare")}, {"notes", read("source_notes", {{"source", number("source")}})}}),
                          read_command("automation.set", {{"channel", number("other")}, {"slot", {std::int64_t{0}}}, {"parameter", text("gain")},
                                       {"points", *find_value(std::get<ValueMap>(std::get<ValueList>(read("automation").data).front().data), "points")}})};
    const auto result = fixture.session.preview(fixture.session.snapshot().revision, copy).state.project;
    CHECK(find_source(*result, {std::get<std::uint64_t>(number("spare").data)})->notes.size() == project.sources.front().notes.size());
    CHECK(result->tracks[1].automation.front().points == project.tracks.front().automation.front().points);
}

TEST_CASE("A device description for a script joins its pages", "[contract]") {
    const auto devices = make_application_devices();
    const Project project{"Pages", 120'000, 1, {}};
    std::size_t most = 0;
    std::vector<const InstrumentProvider*> providers;
    for (const auto* provider : devices.instruments()) providers.push_back(provider);
    for (const auto* provider : devices.processor_effects()) providers.push_back(provider);
    for (const auto* provider : providers) {
        INFO(provider->id);
        const auto device = read_project("device_type", project, devices, {{"type", {std::string(provider->id)}}});
        CHECK(std::get<ValueList>(find_value(std::get<ValueMap>(device.data), "parameters")->data).size() == provider->parameters.size());
        most = std::max(most, provider->parameters.size());
    }
    CHECK(most > device_page_limit);
}
} // namespace
