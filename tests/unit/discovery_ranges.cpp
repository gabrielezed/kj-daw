// Every range that discovery publishes is compared with what the operation accepts (#185): one past either end is
// refused, and both ends pass the field check. A field that falls into the entity ID rule by mistake fails here.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/media_services.hpp>
#include <kj/queries.hpp>
#include <kj/value.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <vector>

namespace {
using namespace kj;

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

// Mono PCM16 at 8 kHz.
std::shared_ptr<const AudioAssetContent> silence(std::uint32_t frames) {
    std::string bytes;
    const auto put = [&](std::uint32_t value, int size) { while (size--) { bytes += static_cast<char>(value & 255); value >>= 8; } };
    bytes += "RIFF"; put(36 + frames * 2, 4);
    bytes += "WAVEfmt "; put(16, 4); put(1, 2); put(1, 2); put(8000, 4); put(16000, 4); put(2, 2); put(16, 2);
    bytes += "data"; put(frames * 2, 4);
    bytes.resize(bytes.size() + frames * 2);
    const auto path = std::filesystem::current_path() / ("ranges-" + std::to_string(std::random_device{}()) + ".wav");
    std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return content;
}

std::vector<std::string> words(const std::string& line) {
    std::istringstream input(line);
    std::vector<std::string> result;
    for (std::string word; input >> word;) result.push_back(word);
    return result;
}

// Digits "a" name an instrument preset and "b" an effect preset.
struct SamplePresets final : DevicePresets {
    DevicePreset find(std::string_view id) const override {
        const auto devices = make_application_devices();
        if (id.front() == 'a') return {std::string(id), "Sound", false, devices.defaults("kj.sampler")};
        return {std::string(id), "Effect", true, devices.effect_defaults("kj.compressor")};
    }
};

// No built-in effect declares a mutation, or one scalar control over the whole published range.
DeviceCatalog catalog_with_operation() {
    static constexpr DeviceOperation operations[]{{"keep", "Keep", "Changes nothing", DeviceOperationKind::mutation, {}, {}, {}, false,
        [](const DeviceOperationContext& context) { return context.state; }}};
    auto catalog = make_application_devices();
    auto provider = std::make_shared<InstrumentProvider>(*catalog.processor_effects().front());
    provider->id = "test.keep";
    provider->name = "Keep";
    provider->operations = operations;
    catalog.admit_effect(std::move(provider));
    static const EffectProvider scalar{"test.scalar", "Scalar", "Value", std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), 0,
        [](int) noexcept { return StereoKernel{1, [](float, std::span<float>, std::span<float>) noexcept {}}; }};
    catalog.register_effect(scalar);
    catalog.use_presets(std::make_shared<SamplePresets>());
    return catalog;
}

// One project where the sample of every operation is valid.
struct Fixture {
    DeviceCatalog devices = catalog_with_operation();
    Session session{Project{"Ranges", 120'000, 1, {}}, devices, application_media_services()};
    std::map<std::string, std::string> ids;

    std::vector<Command> read(std::string line) const {
        for (const auto& [name, id] : ids)
            for (auto at = line.find('{' + name + '}'); at != std::string::npos; at = line.find('{' + name + '}'))
                line.replace(at, name.size() + 2, id);
        std::istringstream input("KJ-EDIT 1\n" + line + "\n");
        return read_batch(input);
    }
    EditResult run(const std::string& line) {
        INFO(line);
        return session.commit(session.snapshot().revision, read(line));
    }
    void name(const std::string& id, const std::string& line) { ids[id] = std::to_string(run(line).created.front()); }

    Fixture() {
        const std::array<Command, 1> admit{AdmitAudioAsset{"Audio", silence(8000)}};
        session.commit(session.snapshot().revision, admit);
        ids["asset"] = std::to_string(session.snapshot().project->assets.front().id.value);
        name("track", "tracks.add \"Lead\"");
        name("other", "tracks.add \"Other\"");
        name("recording", "tracks.add \"Recording\"");
        name("child", "tracks.add-child {other} \"Child\"");
        name("group", "groups.add \"Bus\"");
        name("return", "groups.add \"Return\"");
        name("send", "routing.add-send {track} {return} -600 0");
        run("devices.assign-instrument {track} \"kj.sampler\"");
        name("clip", "clips.add {track} \"Clip\" 0 3840");
        run("midi.add-note {clip} 480 240 60 100");
        const auto& project = *session.snapshot().project;
        ids["note"] = std::to_string(project.sources.front().notes.front().id.value);
        ids["source"] = std::to_string(project.sources.front().id.value);
        ids["spare"] = std::to_string(run("sources.add \"Spare\" 3840").created_sources.front().value);
        name("region", "audio-regions.add {recording} {asset} 0 0 4000");
        run("audio-regions.add-take {region} {asset} 0 0");
        name("next", "audio-regions.split {region} 120");
        name("compressor", "inserts.add {track} \"kj.compressor\" 0");
        name("gate", "inserts.add {track} \"kj.gate\" 0");
        name("keep", "inserts.add {track} \"test.keep\" 0");
        name("scalar", "inserts.add {track} \"test.scalar\" 0");
        name("pattern", "patterns.add \"Pattern\" 3840");
        name("lane", "pattern-lanes.add {pattern} {track} \"Lane\" 0");
        name("lane2", "pattern-lanes.add {pattern} {other} \"Lane 2\" 0");
        name("placement", "pattern-placements.add {pattern} 0");
        name("marker", "markers.add \"Verse\" 0 960");
        ids["tempo"] = std::to_string(run("tempo.add-point 3840 90000").created_timing.front());
        ids["meter"] = std::to_string(run("meter.add-point 7680 3 4").created_timing.front());
        run("automation.set {track} 0 \"gain\" 0:0,480:-600");
    }
};

// Where the ends are valid depends on what the project holds: which entities exist, how long the material is, which
// notes would move. Every other field takes both of its published ends in any project.
bool depends_on_project(std::string_view name, std::string_view type) {
    constexpr std::array material{"offset", "frames", "firstBeat", "fadeIn", "fadeOut", "position", "index", "times", "semitones"};
    return type.ends_with("Id") || type == "tick" || std::ranges::find(material, name) != material.end();
}

// A valid record for every operation. A new operation needs one here.
const std::map<std::string, std::string> samples{
    {"project.set-tempo", "100000"},
    {"tempo.add-point", "960 100000"},
    {"tempo.edit-point", "{tempo} 100000"},
    {"tempo.move-point", "{tempo} 1920"},
    {"tempo.remove-point", "{tempo}"},
    {"tempo.set-ramp", "{tempo} 1"},
    {"meter.add-point", "3840 3 4"},
    {"meter.edit-point", "{meter} 5 4"},
    {"meter.move-point", "{meter} 3840"},
    {"meter.remove-point", "{meter}"},
    {"tracks.add", "\"New\""},
    {"tracks.rename", "{track} \"New\""},
    {"tracks.remove", "{other}"},
    {"tracks.add-child", "{track} \"New\""},
    {"tracks.set-parent", "{recording} {other}"},
    {"tracks.set-audio", "{recording} {asset} 0"},
    {"tracks.move", "{recording} {other} 0"},
    {"tracks.set-gain", "{track} -600"},
    {"tracks.set-pan", "{track} 100"},
    {"tracks.set-mute", "{track} 1"},
    {"tracks.set-solo", "{track} 1"},
    {"master.set-gain", "-600"},
    {"clips.add", "{track} \"New\" 0 960"},
    {"clips.move", "{clip} {track} 960"},
    {"clips.remove", "{clip}"},
    {"clips.rename", "{clip} \"New\""},
    {"clips.resize", "{clip} 1920"},
    {"clips.duplicate", "{clip} {track} 3840"},
    {"clips.duplicate-linked", "{clip} {track} 3840"},
    {"clips.place-source", "{source} {track} \"New\" 3840"},
    {"clips.make-unique", "{clip}"},
    {"clips.rebind-source", "{clip} {spare}"},
    {"clips.split", "{clip} 960"},
    {"midi.add-note", "{clip} 0 240 60 100"},
    {"midi.add-notes", "{clip} 0,240,60,100"},
    {"midi.replace-notes", "{clip} 0,240,60,100"},
    {"midi.edit-note", "{note} 0 240 60 100"},
    {"midi.remove-note", "{note}"},
    {"midi.move-notes", "{clip} 240 1 {note}"},
    {"midi.quantize-notes", "{clip} 240 {note}"},
    {"midi.duplicate-notes", "{clip} {note}"},
    {"sources.add", "\"New\" 960"},
    {"sources.rename", "{source} \"New\""},
    {"sources.resize", "{source} 1920"},
    {"sources.duplicate", "{source} \"New\""},
    {"sources.remove", "{spare}"},
    {"sources.remove-unused", ""},
    {"sources.add-note", "{source} 0 240 60 100"},
    {"sources.add-notes", "{source} 0,240,60,100"},
    {"sources.replace-notes", "{source} 0,240,60,100"},
    {"sources.set-control", "{source} \"cc1\" 0:64"},
    {"sources.replace-control-range", "{source} \"cc1\" 0 480 0:64"},
    {"sources.move-notes", "{source} 240 1 {note}"},
    {"sources.quantize-notes", "{source} 240 {note}"},
    {"sources.duplicate-notes", "{source} {note}"},
    {"devices.assign-instrument", "{track} \"kj.sampler\""},
    {"devices.remove-instrument", "{track}"},
    {"devices.set-parameter", "{track} \"level\" \"f:-3\""},
    {"devices.invoke", "{track} \"clear-markers\" \"none\""},
    {"devices.reset-parameters", "{track}"},
    {"devices.apply-preset", "{track} " + std::string(64, 'a')},
    {"inserts.apply-preset", "{track} {compressor} " + std::string(64, 'b')},
    {"devices.bind-audio", "{track} \"sample\" {asset}"},
    {"assets.rename", "{asset} \"New\""},
    {"assets.set-tempo", "{asset} 100000 0 4"},
    {"assets.clear-tempo", "{asset}"},
    {"assets.remove", "{asset}"},
    {"patterns.add", "\"New\" 960"},
    {"patterns.rename", "{pattern} \"New\""},
    {"patterns.resize", "{pattern} 1920"},
    {"patterns.duplicate", "{pattern} \"New\""},
    {"patterns.remove", "{pattern}"},
    {"pattern-lanes.add", "{pattern} {track} \"New\" 0"},
    {"pattern-lanes.rename", "{pattern} {lane} \"New\""},
    {"pattern-lanes.bind-track", "{pattern} {lane} {other}"},
    {"pattern-lanes.reorder", "{pattern} {lane} 1"},
    {"pattern-lanes.remove", "{pattern} {lane}"},
    {"pattern-placements.add", "{pattern} 7680"},
    {"pattern-placements.move", "{placement} 7680"},
    {"pattern-placements.duplicate", "{placement} 7680 1"},
    {"pattern-placements.make-unique", "{placement}"},
    {"pattern-placements.remove", "{placement}"},
    {"audio-regions.add", "{recording} {asset} 3840 0 1000"},
    {"audio-regions.move", "{region} {recording} 3840"},
    {"audio-regions.trim", "{region} 0 0 500"},
    {"audio-regions.split", "{region} 60"},
    {"audio-regions.remove", "{region}"},
    {"audio-regions.set-fades", "{region} 10 10"},
    {"audio-regions.set-properties", "{region} -600 1 1 255"},
    {"audio-regions.set-time-pitch", "{region} 1000000 -1200"},
    {"audio-regions.set-speed", "{region} -1200"},
    {"audio-regions.set-group", "{region} 1"},
    {"audio-regions.set-take-gain", "{region} -600"},
    {"audio-regions.add-take", "{region} {asset} 0 1"},
    {"audio-regions.select-take", "{region} 1"},
    {"audio-regions.remove-take", "{region} 1 0"},
    {"audio-regions.glue", "{region},{next}"},
    {"groups.add", "\"New\""},
    {"groups.remove", "{group}"},
    {"groups.set-gain", "{group} -600"},
    {"routing.output", "{track} {group}"},
    {"routing.send", "{track} {group} -600"},
    {"routing.add-send", "{track} {group} -600 0"},
    {"routing.remove-send", "{send}"},
    {"routing.set-send-gain", "{send} -600"},
    {"routing.set-send-destination", "{send} {group}"},
    {"routing.set-send-pre", "{send} 1"},
    {"routing.set-send-enabled", "{send} 0"},
    {"inserts.add", "{track} \"test.scalar\" 0"},
    {"inserts.remove", "{track} {gate}"},
    {"inserts.move", "{track} {gate} 0"},
    {"inserts.bypass", "{track} {gate} 1"},
    {"inserts.set-key", "{track} {compressor} {other} 0"},
    {"inserts.set", "{track} {scalar} 0"},
    {"inserts.set-parameter", "{track} {compressor} \"threshold\" \"f:-12\""},
    {"inserts.invoke", "{track} {keep} \"keep\" \"none\""},
    {"automation.set", "{track} 0 \"gain\" 0:0"},
    {"automation.add-points", "{track} 0 \"gain\" 960:0"},
    {"automation.replace-range", "{track} 0 \"gain\" 0 480 0:0"},
    {"automation.repeat-range", "{track} 0 \"gain\" 0 960 2"},
    {"automation.remove-range", "{track} 0 \"gain\" 0 480"},
    {"markers.add", "\"New\" 0 960"},
    {"markers.rename", "{marker} \"New\""},
    {"markers.move", "{marker} 960"},
    {"markers.resize", "{marker} 480"},
    {"markers.remove", "{marker}"},
};

// What some operations need first, in the same batch.
const std::map<std::string, std::string> preparation{
    {"project.set-tempo", "tempo.remove-point {tempo}"},
    {"meter.add-point", "meter.remove-point {meter}"},
    {"tracks.remove", "tracks.remove {child}\npattern-lanes.remove {pattern} {lane2}"},
    {"assets.remove", "audio-regions.remove {region}\naudio-regions.remove {next}\ndevices.remove-instrument {track}"},
    {"patterns.remove", "pattern-placements.remove {placement}"},
};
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

// The typed fields of a text record, as a client with real numbers and tables sends them.
ValueMap typed_fields(std::string_view declaration, const std::vector<std::string>& record) {
    const auto whole = [](std::string_view text) {
        std::int64_t value{};
        REQUIRE(std::from_chars(text.data(), text.data() + text.size(), value).ec == std::errc{});
        return value;
    };
    const auto split = [](const std::string& text, char at) {
        std::vector<std::string> parts;
        std::istringstream input(text);
        for (std::string part; std::getline(input, part, at);) parts.push_back(part);
        return parts;
    };
    ValueMap fields;
    std::istringstream input{std::string(declaration)};
    std::size_t next = 0;
    for (std::string field; input >> field; ++next) {
        const auto colon = field.find(':');
        const auto type = field.substr(colon + 1);
        auto text = record.at(next);
        if (text.front() == '"') text = text.substr(1, text.size() - 2);
        Value value;
        if (type == "string" || type == "digest") value.data = text;
        else if (type == "parameterValue") value.data = text.starts_with("f:") ? Value{whole(std::string_view(text).substr(2))}.data : Value{text}.data;
        else if (type == "noteList") {
            ValueList notes;
            for (const auto& note : split(text, ';')) {
                ValueMap row;
                const auto parts = split(note, ',');
                constexpr std::array names{"start", "duration", "pitch", "velocity"};
                for (std::size_t i = 0; i < names.size(); ++i) row.emplace_back(names[i], Value{whole(parts.at(i))});
                notes.push_back({std::move(row)});
            }
            value.data = std::move(notes);
        } else if (type == "automationPoints") {
            ValueList points;
            for (const auto& point : split(text, ',')) {
                const auto parts = split(point, ':');
                points.push_back({ValueList{{whole(parts.at(0))}, {whole(parts.at(1))}}});
            }
            value.data = std::move(points);
        } else if (type.ends_with("Ids")) {
            ValueList ids;
            for (const auto& id : split(text, ',')) ids.push_back({static_cast<std::uint64_t>(whole(id))});
            value.data = std::move(ids);
        } else {
            value.data = whole(text);
        }
        fields.emplace_back(field.substr(0, colon), std::move(value));
    }
    REQUIRE(next == record.size());
    return fields;
}

std::vector<std::string> filled(const Fixture& fixture, const std::string& sample) {
    auto text = sample;
    for (const auto& [name, id] : fixture.ids)
        for (auto at = text.find('{' + name + '}'); at != std::string::npos; at = text.find('{' + name + '}'))
            text.replace(at, name.size() + 2, id);
    return words(text);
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

        Candidate candidate(base, fixture.devices, application_media_services());
        for (const auto& command : commands) candidate.apply(command);
        const auto created = candidate.apply(read_command(operation.name, fields));
        const auto expected = fixture.session.preview(base.revision, text);
        CHECK(candidate.result().state.project->operator==(*expected.state.project));
        CHECK(candidate.result().created == expected.created);

        // The declared kind and the IDs agree. A send level only creates the send when there is none.
        const auto& [entities, sources, timing, assets] = created;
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
            for (const auto& bad : {missing, wrong}) {
                if (&bad != &missing && fields[i].first == "arguments") continue; // A table of arguments is valid here.
                const auto error = error_of([&] { static_cast<void>(read_command(operation.name, bad)); });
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
    Candidate candidate(base, fixture.devices, application_media_services());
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
            candidate = Candidate(base, fixture.devices, application_media_services());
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
    Candidate candidate(fixture.session.snapshot(), fixture.devices, application_media_services());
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
        {"clips", {{"track", number("track")}}}, {"ordinary_clips", {{"track", number("track")}}}, {"notes", {{"clip", number("clip")}}},
        {"source_notes", {{"source", number("source")}}}, {"source_controls", {{"source", number("source")}}},
        {"pattern_lanes", {{"pattern", number("pattern")}}}, {"timing", {{"tick", {std::int64_t{960}}}}}, {"device_type", {{"type", text("kj.sampler")}}},
        {"device_operation", {{"channel", number("track")}, {"slot", {std::int64_t{0}}}, {"operation", text("count-attacks")}, {"arguments", {ValueMap{}}}}},
        {"device_values", {{"channel", number("track")}, {"slot", {std::int64_t{0}}}}},
        {"device_value_for_text", {{"channel", number("track")}, {"slot", {std::int64_t{0}}}, {"parameter", text("level")}, {"text", text("-6 dB")}}},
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
