#pragma once

// One project where a sample of every operation is valid, for tests that go through the whole registry.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/media_services.hpp>
#include <kj/value.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace kj::test {

// Mono PCM16 at 8 kHz.
inline std::shared_ptr<const AudioAssetContent> silence(std::uint32_t frames) {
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

inline std::vector<std::string> words(const std::string& line) {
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
inline DeviceCatalog catalog_with_operation() {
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

// The application's services with a library where every sound is the same recording.
inline const MediaServices& services_with_library() {
    static const MediaServices services = [] {
        auto result = application_media_services();
        result.library = [content = silence(4000)](std::string_view) { return LibraryAudio{"Library sound", content}; };
        return result;
    }();
    return services;
}

// One project where the sample of every operation is valid.
struct Fixture {
    DeviceCatalog devices = catalog_with_operation();
    Session session{Project{"Ranges", 120'000, 1, {}}, devices, services_with_library()};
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
        name("twin", "tracks.add \"Twin\"");
        run("audio-regions.add {twin} {asset} 0 0 4000");
        name("pair", "relations.add \"same-source\" {recording} {twin} \"proposed\" \"agent\" \"\"");
        name("compressor", "inserts.add {track} \"kj.compressor\" 0");
        name("gate", "inserts.add {track} \"kj.gate\" 0");
        name("envelope", "inserts.add {track} \"kj.envelope\" 0");
        name("convolver", "inserts.add {track} \"kj.convolver\" 0");
        name("keep", "inserts.add {track} \"test.keep\" 0");
        name("scalar", "inserts.add {track} \"test.scalar\" 0");
        name("pattern", "patterns.add \"Pattern\" 3840");
        name("lane", "pattern-lanes.add {pattern} {track} \"Lane\" 0");
        name("lane2", "pattern-lanes.add {pattern} {other} \"Lane 2\" 0");
        name("placement", "pattern-placements.add {pattern} 0");
        name("marker", "markers.add \"Verse\" 0 960");
        name("relation", "relations.add \"double\" {track} {other} \"proposed\" \"agent\" \"\"");
        name("script", "scripts.add \"Idea\" \"return\\\\n1\" \"{}\" 5");
        run("scripts.set-results {script} " + ids["track"] + ' ' + std::to_string(std::stoull(ids["track"]) + 1) + " 0 0");
        ids["tempo"] = std::to_string(run("tempo.add-point 3840 90000").created_timing.front());
        ids["meter"] = std::to_string(run("meter.add-point 7680 3 4").created_timing.front());
        run("automation.set {track} 0 \"gain\" 0:0,480:-600");
        name("idle", "variants.try {twin} 0 0 \"Idle\"");
        name("variant", "variants.try {twin} 0 0 \"Playing\"");
        ids["part"] = std::to_string(session.snapshot().project->parts.front().id.value);
        name("mix", "variants.try-sound {twin},{return},0 \"Mix\"");
        run("groups.set-gain {return} -50\nmaster.set-gain -50"); // The versions of a sound differ.
        ids["sound"] = std::to_string(session.snapshot().project->sounds.front().id.value);
        run("variants.keep-audio 0 " + ids["asset"] + " 1798700000");
    }
};

// A valid record for every operation. A new operation needs one here.
inline const std::map<std::string, std::string> samples{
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
    {"tracks.add-from-item", "{region} \"kj.sampler\" 0 0 0"},
    {"tracks.move", "{recording} {other} 0"},
    {"tracks.set-gain", "{track} -600"},
    {"tracks.set-pan", "{track} 100"},
    {"tracks.set-mute", "{track} 1"},
    {"tracks.set-polarity", "{track} 1"},
    {"tracks.align-phase", "{recording} {track} 0 3840 0"},
    {"tracks.set-input", "{track} 1 1 0 0"},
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
    {"devices.set-label", "{track} \"Room\" 1"},
    {"inserts.set-label", "{track} {compressor} \"Cabinet\" 0"},
    {"inserts.apply-preset", "{track} {compressor} " + std::string(64, 'b')},
    {"devices.bind-audio", "{track} \"sample\" {asset}"},
    {"assets.add-from-library", std::string(64, 'c') + " \"New\""},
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
    {"audio-regions.place", "{recording} {asset} 3840 0 1000 100 1000000 100 10 10 -600 1"},
    {"audio-regions.align", "{region} {recording} 3840"},
    {"audio-regions.duplicate", "{region} {recording} 3840"},
    {"audio-regions.add-repeats", "{region} 1 960 0 0"},
    {"audio-regions.set-snap", "{region} 100"},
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
    {"inserts.bypass-all", "{track} 1"},
    {"inserts.set-key", "{track} {compressor} {other} 0"},
    {"inserts.set-notes", "{track} {envelope} {other}"},
    {"inserts.set", "{track} {scalar} 0"},
    {"inserts.set-parameter", "{track} {compressor} \"threshold\" \"f:-12\""},
    {"inserts.bind-audio", "{track} {convolver} \"ir-a\" {asset}"},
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
    {"tracks.set-midi-output", "{track} \"x\" \"y\" 4 128 128 2"},
    {"tracks.set-midi-input", "{track} \"\" \"\" 4"},
    {"tracks.set-role", "{track} \"microphone\""},
    {"relations.add", "\"bleed\" {track} {other} \"proposed\" \"agent\" \"Hi-hat\""},
    {"relations.set-state", "{relation} \"confirmed\""},
    {"relations.set-note", "{relation} \"Second-pass\""},
    {"relations.measure", "{pair}"},
    {"relations.remove", "{relation}"},
    {"scripts.add", "\"New\" \"return\\\\t2\" \"{}\" 7"},
    {"scripts.rename", "{script} \"New\""},
    {"scripts.set-source", "{script} \"return\\\\n3\""},
    {"scripts.append-source", "{script} \"+1\""},
    {"scripts.set-arguments", "{script} \"{}\" 9"},
    {"scripts.set-results", "{script} 1 2 0 0"},
    {"scripts.remove", "{script}"},
    {"variants.try", "{track},{other} 0 1920 \"\""},
    {"variants.select", "{twin} 0 0 0"},
    {"variants.try-sound", "all \"\""},
    {"variants.select-sound", "0,{twin} 0"},
    {"variants.send-settings", "{twin} 0 \"gain\""},
    {"variants.rename", "{variant} \"New\""},
    {"variants.set-colour", "{variant} 255"},
    {"variants.keep-audio", "{variant} {asset} 1798710000"},
    {"variants.forget-audio", "0"},
    {"variants.put-away", "{variant} 1"},
    {"variants.remove", "{idle}"},
};

// What some operations need first, in the same batch.
inline const std::map<std::string, std::string> preparation{
    {"project.set-tempo", "tempo.remove-point {tempo}"},
    {"meter.add-point", "meter.remove-point {meter}"},
    {"tracks.remove", "tracks.remove {child}\npattern-lanes.remove {pattern} {lane2}"},
    {"assets.remove", "variants.forget-audio 0\ntracks.remove {twin}\naudio-regions.remove {region}\naudio-regions.remove {next}\ndevices.remove-instrument {track}"},
    {"patterns.remove", "pattern-placements.remove {placement}"},
    {"variants.send-settings", "tracks.set-gain {twin} -200"},
};

// The typed fields of a text record, as a client with real numbers and tables sends them.
inline ValueMap typed_fields(std::string_view declaration, const std::vector<std::string>& record) {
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
        auto type = field.substr(colon + 1);
        if (type.ends_with('?')) type.pop_back(); // Optional. The samples give every field.
        auto text = record.at(next);
        if (text.front() == '"') text = text.substr(1, text.size() - 2);
        Value value;
        if (type == "string" || type == "digest") value.data = text;
        else if (type == "text") value.data = unescape_lines(unescape_lines(text)); // The quoted field, then its own escapes.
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
        } else if (type == "channelIds" && text == "all") {
            value.data = text;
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

inline std::vector<std::string> filled(const Fixture& fixture, const std::string& sample) {
    auto text = sample;
    for (const auto& [name, id] : fixture.ids)
        for (auto at = text.find('{' + name + '}'); at != std::string::npos; at = text.find('{' + name + '}'))
            text.replace(at, name.size() + 2, id);
    return words(text);
}

} // namespace kj::test
