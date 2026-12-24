// Every range that discovery publishes is compared with what the operation accepts (#185): one past either end is
// refused, and both ends pass the field check. A field that falls into the entity ID rule by mistake fails here.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/media_services.hpp>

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
} // namespace
