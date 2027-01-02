#pragma once

// What the live session offers, without the session itself: every method with its permission and typed fields. The same
// description answers discovery and is shipped inside kj-mcp (ADR-071).

#include <kj/api.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/combine.hpp>
#include <kj/listening.hpp>
#include <kj/output_name.hpp>
#include <kj/persistence.hpp>
#include <kj/project_plan.hpp>
#include <kj/script_run.hpp>
#include <kj/value.hpp>
#include <kj/track_export.hpp>
#include <kj/version_export.hpp>
#include <kj/wave_export.hpp>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <span>
#include <sstream>
#include <string>
#include <string_view>

namespace kj::ui::live_methods {
using juce::var;
inline constexpr int page_limit = 128;
inline constexpr std::size_t batch_limit = 64, max_bounce_items = 128;

inline var object(std::initializer_list<std::pair<const char*, var>> fields) {
    const juce::DynamicObject::Ptr output(new juce::DynamicObject());
    for (const auto& [key, value] : fields) output->setProperty(key, value);
    return var(output.get());
}

inline var number(std::uint64_t value) { return juce::String(std::to_string(value)); }
// A value of the shared query module. Clients read IDs and exact counts as text.
inline var client_value(const Value& value) {
    struct {
        var operator()(std::monostate) const { return {}; }
        var operator()(bool item) const { return item; }
        var operator()(std::int64_t item) const { return static_cast<juce::int64>(item); }
        var operator()(std::uint64_t item) const { return number(item); }
        var operator()(double item) const { return item; }
        var operator()(const std::string& item) const { return juce::String::fromUTF8(item.data(), static_cast<int>(item.size())); }
        var operator()(const ValueList& items) const {
            juce::Array<var> list;
            for (const auto& item : items) list.add(client_value(item));
            return list;
        }
        var operator()(const ValueMap& fields) const {
            auto* table = new juce::DynamicObject;
            var result(table);
            for (const auto& [name, item] : fields) table->setProperty(juce::Identifier(juce::String::fromUTF8(name.c_str())), client_value(item));
            return result;
        }
    } convert;
    return std::visit(convert, value.data);
}
inline var tick_value(Tick value) { return static_cast<juce::int64>(value.value); }

enum Method {
    hello, request_access, request_scopes, permissions, describe, discover, discover_timing, discover_production, discover_devices,
    discover_assets, discover_patterns, discover_routing, disconnect, tracks, clips, notes, sources, source_notes, source_controls, tempos, meters, markers_list, relations_list, connections_list, scripts_list, script_text, script_results, variants_list, variant_parts, variant_content, variant_sounds, variant_sound_content, variant_sound_differences,
    production_tracks, device_tracks, asset_list, resource_tracks, routing_list, patterns_list, lanes_list, placements_list, ordinary_clips, plugins_list, instruments_list, inserts_list, automation_list,
    timing_position, device_describe, device_query, device_values, device_match, item_instrument, notes_outside_key, notes_key, presets_list, selection, changes, plan_document, preview, commit, apply_document, undo, redo, history_discover, history_invoke, history_snapshot,
    assets_import, assets_import_files, assets_import_status, assets_import_cancel,
    project_save, project_save_as, export_wav, export_tracks, export_versions, files_status, files_cancel,
    preset_save, preset_rename, preset_remove, preset_export, preset_import,
    library_list, library_rescan, library_add, library_set_tag, library_analyze,
    script_run, script_status, script_commit, script_cancel, script_release,
    runtime_discover, transport_status, device_status, midi_inputs, midi_outputs,
    transport_play, transport_pause, transport_stop, transport_seek, transport_pattern_loop, transport_restart_effect, transport_restart_instrument, transport_meters, transport_latency,
    audio_discover, render_submit, render_list, render_status, render_describe, render_cancel, render_release,
    analysis_submit, analysis_tracks, analysis_asset, analysis_fit, analysis_fit_candidates, analysis_list, analysis_status, analysis_result, analysis_cancel, analysis_release,
    bounce_submit, bounce_list, bounce_status, bounce_cancel
};

inline constexpr std::array scope_names{"project.read", "project.write", "transport.read", "transport.control", "device.read",
    "audio.render", "audio.analyze", "history.read", "history.checkpoint", "history.manage", "history.restore",
    "assets.import", "project.save", "audio.export", "presets.manage", "library.read", "library.add"};
inline constexpr unsigned every_scope = (1u << scope_names.size()) - 1u;
inline constexpr unsigned project_read = 1u, project_write = 2u, transport_read = 4u, transport_control = 8u, audio_render_scope = 32u;

inline unsigned scope_for(std::string_view name) {
    const auto found = std::ranges::find(scope_names, name);
    return found == scope_names.end() ? 0u : (1u << (found - scope_names.begin()));
}

inline var scope_list(unsigned scopes) {
    juce::Array<var> values;
    for (const auto* name : scope_names)
        if (scopes & scope_for(name)) values.add(var(name));
    return values;
}

inline constexpr struct MethodInfo {
    const char* name;
    const char* permission;
    const char* parameters;
    const char* query_kind{};
} methods[] = {
    {"session.hello", "public", ""},
    {"session.request", "public", "\"client label\""},
    {"session.request-scopes", "public", "\"client label\" scope,scope"},
    {"session.permissions", "authorized", ""},
    {"session.describe", "project.read", ""},
    {"api.discover", "project.read", ""},
    {"api.discover-timing", "project.read", ""},
    {"api.discover-production", "project.read", ""},
    {"api.discover-devices", "project.read", ""},
    {"api.discover-assets", "project.read", ""},
    {"api.discover-patterns", "project.read", ""},
    {"api.discover-routing", "project.read", ""},
    {"session.disconnect", "authorized", ""},
    {"tracks.list", "project.read", "revision offset limit", "tracks"},
    {"clips.list", "project.read", "revision trackId offset limit", "clips"},
    {"midi.notes.list", "project.read", "revision clipId offset limit", "notes"},
    {"sources.list", "project.read", "revision offset limit", "sources"},
    {"sources.notes.list", "project.read", "revision sourceId offset limit", "source_notes"},
    {"sources.controls.list", "project.read", "revision sourceId offset limit", "source_controls"},
    {"tempo.list", "project.read", "revision offset limit", "tempos"},
    {"meter.list", "project.read", "revision offset limit", "meters"},
    {"markers.list", "project.read", "revision offset limit", "markers"},
    {"relations.list", "project.read", "revision offset limit", "relations"},
    {"tracks.connections", "project.read", "revision trackId offset limit", "connections"},
    // SCRIPT-001 (ADR-132): the scripts saved in the project, their text in pieces, and what they made.
    {"scripts.list", "project.read", "revision offset limit", "scripts"},
    {"scripts.text", "project.read", "revision scriptId offset limit", "script_text"},
    {"scripts.results", "project.read", "revision scriptId offset limit", "script_results"},
    // VARIANT-001 (ADR-118): variants of what tracks play. Content rows cover the versions that wait as well.
    {"variants.list", "project.read", "revision offset limit", "variants"},
    {"variants.parts", "project.read", "revision offset limit", "variant_parts"},
    {"variants.content", "project.read", "revision partId offset limit", "variant_content"},
    {"variants.sounds", "project.read", "revision offset limit", "variant_sounds"},
    {"variants.sound-content", "project.read", "revision soundId offset limit", "variant_sound_content"},
    {"variants.sound-differences", "project.read", "revision soundId offset limit", "variant_sound_differences"},
    {"production.tracks", "project.read", "revision offset limit", "production"},
    {"devices.tracks", "project.read", "revision offset limit", "devices"},
    {"assets.list", "project.read", "revision offset limit", "assets"},
    {"resources.tracks", "project.read", "revision offset limit", "resources"},
    {"routing.list", "project.read", "revision offset limit", "routing"},
    {"patterns.list", "project.read", "revision offset limit", "patterns"},
    {"pattern-lanes.list", "project.read", "revision patternId offset limit", "pattern_lanes"},
    {"pattern-placements.list", "project.read", "revision offset limit", "pattern_placements"},
    {"clips.list-ordinary", "project.read", "revision trackId offset limit", "ordinary_clips"},
    {"plugins.list", "project.read", "revision offset limit", "plugins"},
    // ADR-099: short lists for clients that pay for every character they read.
    {"instruments.list", "project.read", "revision offset limit", "instruments"},
    {"inserts.list", "project.read", "revision offset limit [channelId] [\"filter\"]", "inserts"},
    {"automation.list", "project.read", "revision offset limit [channelId]", "automation"},
    {"timing.position", "project.read", "revision tick sampleRateHz", "timing"},
    // ADR-060: one loaded device type, with a page of its parameters.
    {"devices.describe", "project.read", "revision \"type\" offset limit [\"filter\"]", "device_type"},
    // API-011: a provider-declared query (ADR-036); slot 0 addresses the track instrument. Operations that
    // read audio also require audio.analyze.
    {"devices.query", "project.read", "revision channelId slotId \"operation\" \"arguments\"", "device_operation"},
    // ADR-078: what a device shows for its current values, and the value behind a text. A plug-in answers in its own
    // process, so the first reply can be {"state":"pending"}: ask again.
    {"devices.values", "project.read", "revision channelId slotId offset limit [\"filter\"]", "device_values"},
    {"devices.value-for-text", "project.read", "revision channelId slotId \"parameter\" \"text\"", "device_value_for_text"},
    // ADR-098: what tracks.add-from-item would make of an audio item. Also requires audio.analyze.
    {"devices.from-item", "project.read", "revision regionId \"type\" [startFrame endFrame] [slices]", "instrument_from_item"},
    // #224: notes of a track whose heard pitch lies outside a key and scale. Requires audio.analyze when reading bound audio.
    {"tracks.notes-outside-key", "project.read", "revision trackId \"key\" scale offset limit", "notes_outside_key"},
    // #264 (ADR-140): key and scale candidates derived from written notes in a section or tick range. Requires audio.analyze when reading bound audio.
    {"tracks.notes-key", "project.read", "revision full|ticks|section [startTick endTick | \"section\"] [trackId,...]", "notes_key"},
    // ADR-079: the user's preset library. devices.apply-preset and inserts.apply-preset use its IDs in a transaction.
    {"presets.list", "project.read", "revision offset limit [\"type\"]", "presets"},
    {"ui.selection.get", "project.read", "", "selection"},
    // ADR-073: which entities and fields changed after a revision that the client read.
    {"project.changes", "project.read", "since offset limit", "changes"},
    // ADR-059: the operations that reach a described project, and one edit that applies them.
    {"project.plan", "project.write", "baseRevision + KJ-PLAN document"},
    // ADR-099: `short` answers with the created objects by kind and the number of notes.
    {"transaction.preview", "project.write", "baseRevision [short] + KJ-EDIT batch"},
    {"transaction.commit", "project.write", "baseRevision [\"step\"] [short] + KJ-EDIT batch"},
    {"project.apply", "project.write", "baseRevision [\"step\"] [short] + KJ-PLAN document"},
    {"history.undo", "project.write", "baseRevision"},
    {"history.redo", "project.write", "baseRevision"},
    {"history.discover", "project.read", ""},
    {"history.invoke", "history.read", "action baseRevision [token] [fields]"},
    {"history.snapshot", "history.read", "query checkpoint baseRevision [parent] offset limit"},
    {"assets.import", "assets.import", "baseRevision \"path\" \"name\""},
    {"assets.import-files", "assets.import", "baseRevision + KJ-IMPORT batch of \"path\" \"name\""},
    {"assets.import-status", "assets.import", "importId"},
    {"assets.import-cancel", "assets.import", "importId"},
    // ADR-051: the client proposes a file name. KJ picks the folder and asks the musician.
    {"project.save", "project.save", "baseRevision"},
    {"project.save-as", "project.save", "baseRevision \"name\""},
    // ADR-061, ADR-111: the choices of the Render window, in this order and each optional.
    {"export.wav", "audio.export", "baseRevision \"name\" sampleRateHz full|ticks|section [startTick endTick | \"section\"] [pcm16|pcm24|float32] [dither] [auto|full|trim|cut] [silenceDb with trim] [solo] [wav|flac|ogg|mp3] [quality|bitrateKbps] [mono] [lufs target] [peak target] [truePeak ceiling]"},
    // ADR-074, ADR-111: separate files of tracks and groups in one new folder.
    {"export.tracks", "audio.export", "baseRevision \"folder name\" sampleRateHz full|ticks|section [startTick endTick | \"section\"] before|after|both [trackOrGroupId,...] [pcm16|pcm24|float32] [dither] [auto|full|trim|cut] [silenceDb with trim] [wav|flac|ogg|mp3] [quality|bitrateKbps]"},
    // ADR-131: whole mixes of several variants in one new folder. Without a list, the suggested ones.
    {"export.versions", "audio.export", "baseRevision \"folder name\" sampleRateHz full|ticks|section [startTick endTick | \"section\"] [variantId,...] [pcm16|pcm24|float32] [dither] [auto|full|trim|cut] [silenceDb with trim] [wav|flac|ogg|mp3] [quality|bitrateKbps]"},
    {"files.status", "authorized", "requestId"},
    {"files.cancel", "authorized", "requestId"},
    {"presets.save", "presets.manage", "baseRevision channelId slotId \"name\""},
    {"presets.rename", "presets.manage", "preset \"name\""},
    {"presets.remove", "presets.manage", "preset"},
    // ADR-080: preset files that other hosts read too. The musician confirms each file. Follow it with files.status.
    {"presets.export", "presets.manage", "preset \"name\""},
    {"presets.import", "presets.manage", "\"type\" \"path\" \"name\""},
    // ADR-115: the sounds that the musician keeps outside any project. library.read covers every folder, also a later one,
    // and assets.add-from-library in a transaction. Nothing here removes a sound: that stays with the musician.
    {"library.list", "library.read", "offset limit \"text\" [\"folder\"]"},
    {"library.rescan", "library.read", ""},
    {"library.add-asset", "library.add", "baseRevision assetId [\"name\"]"},
    // ADR-116: a corrected tag holds until it returns to the detected one, without a value.
    {"library.set-tag", "library.add", "soundId kind|root|key|tempo [\"value\"]"},
    {"library.analyze", "library.read", "soundId"},
    // SCRIPT-001 (ADR-084): one Lua program, run on a private candidate. Preview and commit also need project.write.
    {"script.run", "project.read", "baseRevision check|read|preview|commit seed|- [\"step\" [save \"name\"] [saved \"name\"]] + KJ-SCRIPT source and arguments"},
    {"script.status", "authorized", "runId"},
    {"script.commit", "project.write", "runId"},
    {"script.cancel", "authorized", "runId"},
    {"script.release", "authorized", "runId"},
    {"runtime.discover", "authorized", ""},
    {"transport.status", "transport.read", ""},
    {"device.status", "device.read", ""},
    {"midi.inputs", "device.read", ""},
    {"midi.outputs", "device.read", ""},
    {"transport.play", "transport.control", ""},
    {"transport.pause", "transport.control", ""},
    {"transport.stop", "transport.control", ""},
    {"transport.seek", "transport.control", "positionTicks"},
    {"transport.loop-pattern", "transport.control", "patternId [milliBpm]"},
    {"transport.restart-effect", "transport.control", "channelId slotId \"type\" generation"},
    {"transport.restart-instrument", "transport.control", "channelId \"type\" generation"},
    {"transport.meters", "transport.read", "revision offset limit", "meters_live"},
    {"transport.latency", "transport.read", ""},
    {"audio.discover", "authorized", ""},
    {"render.submit", "audio.render", "[checkpoint-](revision|candidate)[-stereo]|run[-stereo] baseRevision sampleRateHz full|ticks|section [startTick endTick | \"section\"] [checkpointId|runId] [tracks trackId,...] [+ KJ-EDIT batch for candidate]"},
    {"render.list", "audio.render", ""},
    {"render.status", "audio.render", "jobId"},
    {"render.describe", "audio.render", "jobId"},
    {"render.cancel", "audio.render", "jobId"},
    {"render.release", "audio.render", "jobId"},
    {"analysis.submit", "audio.analyze", "renderId waveformBins full|frames|section [startFrame endFrame | \"section\"] [analyzers all|ID,... [bars] [events] [compare renderId|stems trackId,...]]"},
    {"analysis.tracks", "audio.analyze", "baseRevision sampleRateHz full|ticks|section [startTick endTick | \"section\"] barsPerSection all|ID,... [mixOnly | trackId,...] [+ KJ-EDIT batch for candidate]"},
    {"analysis.asset", "audio.analyze", "baseRevision assetId full|frames [startFrame endFrame] [summary [phraseOffset]] [cuts [cutOffset]]"},
    {"analysis.fit", "audio.analyze", "baseRevision regionId milliBpm|0 [trackId,...]"},
    {"analysis.fit-candidates", "audio.analyze", "baseRevision positionTicks milliBpm|0 assetId,... [trackId,...]"},
    {"analysis.list", "audio.analyze", ""},
    {"analysis.status", "audio.analyze", "jobId"},
    {"analysis.result", "audio.analyze", "jobId"},
    {"analysis.cancel", "audio.analyze", "jobId"},
    {"analysis.release", "audio.analyze", "jobId"},
    // RENDER-001 (ADR-075): a channel becomes an asset of this project. Also needs project.write.
    {"bounce.submit", "audio.render", "baseRevision channelId \"name\" sampleRateHz full|ticks|section [startTick endTick | \"section\"] [itemId,...] [beforeEffects] [cutTail] [assetOnly] [muteOriginal] [keepVariant]"},
    {"bounce.list", "audio.render", ""},
    {"bounce.status", "audio.render", "jobId"},
    {"bounce.cancel", "audio.render", "jobId"}
};

static_assert(std::size(methods) == bounce_cancel + 1);

// Descriptors follow header order. Keep the legacy parameter strings for older clients.
inline var field(const char* name, const char* type, bool optional = false) {
    auto result = object({{"name", name}, {"type", type}, {"optional", optional}});
    auto& out = *result.getDynamicObject();
    const std::string_view kind(type), key(name);
    auto bounds = [&](var low, var high) {
        out.setProperty("minimum", low);
        out.setProperty("maximum", high);
    };
    if (kind == "revision") bounds("0", "18446744073709551615");
    if (kind == "id") bounds(key == "channelId" || key == "slotId" || key == "keepVariant" ? "0" : "1", number(max_entity_id));
    if (kind == "offset") bounds(0, "18446744073709551615");
    if (kind == "limit") bounds(1, page_limit);
    if (kind == "tick") bounds(0, tick_value({max_tick}));
    if (kind == "digest") out.setProperty("pattern", "^[0-9a-f]{64}$");
    if (kind == "target") out.setProperty("pattern", "^(working|[0-9a-f]{64})$");
    if (kind == "keys") {
        out.setProperty("maxItems", int(combine_max_take));
        out.setProperty("itemPattern", "^[A-Za-z0-9:/._-]{1,256}$");
    }
    if (kind == "string")
        out.setProperty("maxUtf8Bytes", key == "label" || key == "step" ? 64 : key == "operation" ? 96 :
            key == "arguments" ? 160 : key == "path" ? 512 : int(max_version_name_bytes));
    if (kind == "batch") {
        out.setProperty("follows", "KJ-EDIT 1");
        out.setProperty("minItems", 1);
        out.setProperty("maxItems", int(batch_limit));
    }
    if (kind == "document") {
        out.setProperty("follows", "KJ-PLAN 1");
        out.setProperty("maxUtf8Bytes", int(max_plan_document_bytes));
    }
    if (key == "sampleRateHz") bounds(int(render_min_rate), int(render_max_rate));
    if (key == "waveformBins") bounds(0, int(max_waveform_bins));
    if (key == "startFrame" || key == "endFrame") bounds(0, int(render_max_seconds * render_max_rate));
    if (kind == "csv" || kind == "ids") out.setProperty("minItems", 1);
    if (key == "analyzers") out.setProperty("maxItems", int(listening_max_analyzers));
    if (key == "scopes") {
        out.setProperty("maxItems", int(scope_names.size()));
        out.setProperty("choices", scope_list(~0u));
    }
    if (key == "stems") out.setProperty("maxItems", int(listening_max_stems));
    if (key == "items") out.setProperty("maxItems", int(max_bounce_items));
    if (key == "tracks") out.setProperty("maxItems", int(listening_table_max_rows));
    if (key == "barsPerSection") {
        bounds(0, 1000);
        out.setProperty("default", 0);
    }
    if (key == "offset" || key == "waveformBins") out.setProperty("default", 0);
    if (key == "limit") out.setProperty("default", page_limit);
    if (key == "sampleRateHz") out.setProperty("default", 48000);
    if (key == "slotId") out.setProperty("default", "0");
    return result;
}

// ADR-059: an operation may name what it creates for the ID fields of later ones.
inline var named_batch(bool optional = false) {
    auto result = field("operations", "batch", optional);
    result.getDynamicObject()->setProperty("namePattern", "^\\$[A-Za-z0-9_-]{1,32}$");
    return result;
}

inline var choices(const char* name, juce::Array<var> values) {
    auto result = field(name, "enum");
    result.getDynamicObject()->setProperty("enum", values);
    return result;
}

inline juce::Array<var> history_fields(const HistoryOperation& op) {
    juce::Array<var> fields;
    std::istringstream input(op.fields);
    for (std::string pair; input >> pair;) {
        const auto colon = pair.find(':');
        fields.add(field(pair.substr(0, colon).c_str(), pair.substr(colon + 1).c_str()));
    }
    return fields;
}

inline juce::Array<var> method_fields(Method method) {
    const auto base = field("baseRevision", "revision");
    const auto revision = field("revision", "revision");
    const auto offset = field("offset", "offset"), limit = field("limit", "limit");
    if ((method >= tracks && method <= automation_list) || method == transport_meters) {
        const char* parent = method == clips || method == ordinary_clips || method == connections_list ? "trackId" : method == notes ? "clipId" :
            method == source_notes || method == source_controls ? "sourceId" : method == lanes_list ? "patternId" : method == variant_content ? "partId" : method == variant_sound_content || method == variant_sound_differences ? "soundId" :
            method == script_text || method == script_results ? "scriptId" : nullptr;
        if (parent) return {revision, field(parent, "id"), offset, limit};
        // #98: an optional trailing channel (track, group or 0 for the master) narrows the automation page.
        if (method == automation_list) return {revision, offset, limit, field("channelId", "id", true)};
        if (method == inserts_list) return {revision, offset, limit, field("channelId", "id", true), field("filter", "string", true)};
        return {revision, offset, limit};
    }
    switch (method) {
    case request_access: return {field("label", "string")};
    case request_scopes: return {field("label", "string"), field("scopes", "csv")};
    case timing_position: return {revision, field("tick", "tick"), field("sampleRateHz", "integer")};
    case device_describe: return {revision, field("type", "string"), offset, limit, field("filter", "string", true)};
    case changes: return {field("since", "revision"), offset, limit};
    case device_query: return {revision, field("channelId", "id"), field("slotId", "id"),
        field("operation", "string"), field("arguments", "string")};
    case device_values: return {revision, field("channelId", "id"), field("slotId", "id"), offset, limit, field("filter", "string", true)};
    case device_match: return {revision, field("channelId", "id"), field("slotId", "id"), field("parameter", "string"), field("text", "string")};
    case item_instrument: {
        const auto frame = [](const char* name) {
            auto result = field(name, "integer", true);
            result.getDynamicObject()->setProperty("maximum", static_cast<juce::int64>(max_audio_asset_samples));
            return result;
        };
        return {revision, field("regionId", "id"), field("type", "string"), frame("startFrame"), frame("endFrame"), field("slices", "flag", true)};
    }
    case notes_outside_key:
        return {revision, field("trackId", "id"), field("key", "string"),
                choices("scale", {"major", "minor", "harmonic-minor"}), offset, limit};
    case notes_key: {
        auto range = choices("range", {"full", "ticks", "section"});
        range.getDynamicObject()->setProperty("default", "full");
        auto tracks = field("tracks", "ids", true);
        tracks.getDynamicObject()->setProperty("minItems", 1);
        tracks.getDynamicObject()->setProperty("maxItems", int(listening_table_max_rows));
        return {revision, range, field("startTick", "tick", true), field("endTick", "tick", true),
                field("section", "string", true), tracks};
    }
    case presets_list: return {revision, offset, limit, field("type", "string", true)};
    case preset_save: return {base, field("channelId", "id"), field("slotId", "id"), field("name", "string")};
    case preset_rename: return {field("preset", "digest"), field("name", "string")};
    case preset_remove: return {field("preset", "digest")};
    case preset_export: {
        auto name = field("name", "string");
        name.getDynamicObject()->setProperty("maxUtf8Bytes", int(max_output_name_bytes));
        return {field("preset", "digest"), name};
    }
    case preset_import: return {field("type", "string"), field("path", "string"), field("name", "string")};
    case library_list: {
        // Every word of `text` must appear. An empty text matches all.
        auto text = field("text", "string"), folder = field("folder", "string", true);
        text.getDynamicObject()->setProperty("default", "");
        folder.getDynamicObject()->setProperty("maxUtf8Bytes", 512);
        return {offset, limit, text, folder};
    }
    case library_add: return {base, field("assetId", "id"), field("name", "string", true)};
    case library_set_tag: return {field("soundId", "digest"), choices("tag", {"kind", "root", "key", "tempo"}), field("value", "string", true)};
    case library_analyze: return {field("soundId", "digest")};
    case plan_document: return {base, field("description", "document")};
    case apply_document: return {base, field("step", "string", true), field("short", "flag", true), field("description", "document")};
    case preview: return {base, field("short", "flag", true), named_batch()};
    // #77: consecutive commits that repeat one step name form one named undo step.
    case commit: return {base, field("step", "string", true), field("short", "flag", true), named_batch()};
    case undo: case redo: return {base};
    case history_invoke: {
        juce::Array<var> actions, variants;
        for (const auto& op : history_operations) {
            actions.add(var(op.name));
            variants.add(object({{"name", op.name}, {"fields", history_fields(op)},
                {"requiresToken", std::string_view(op.name) != "context"}, {"mutation", op.mutation}}));
        }
        auto args = field("fields", "object", true);
        args.getDynamicObject()->setProperty("variants", variants);
        return {choices("action", actions), base, field("token", "digest", true), args};
    }
    case history_snapshot: {
        juce::Array<var> pages;
        for (int i = tracks; i <= automation_list; ++i)
            if (i != plugins_list) pages.add(var(methods[i].name));
        return {choices("query", pages), field("checkpoint", "digest"), base, field("parent", "id", true), offset, limit};
    }
    case assets_import: return {base, field("path", "string"), field("name", "string")};
    // One confirmation covers every listed file.
    case assets_import_files: {
        auto files = field("files", "batch");
        files.getDynamicObject()->setProperty("follows", "KJ-IMPORT 1");
        return {base, files};
    }
    case project_save: return {base};
    case project_save_as: case export_wav: case export_tracks: case export_versions: {
        auto name = field("name", "string");
        name.getDynamicObject()->setProperty("maxUtf8Bytes", int(max_output_name_bytes));
        if (method == project_save_as) return {base, name};
        auto samples = choices("sampleFormat", {"pcm16", "pcm24", "float32"}), tail = choices("tail", {"auto", "full", "trim", "cut"});
        auto file_format = choices("fileFormat", {"wav", "flac", "ogg", "mp3"});
        auto silence = field("silenceDb", "integer", true);
        auto quality = field("quality", "integer", true);
        auto bitrate = field("bitrateKbps", "integer", true);
        for (auto* option : {&samples, &tail, &file_format}) option->getDynamicObject()->setProperty("optional", true);
        silence.getDynamicObject()->setProperty("minimum", wave_silence_min_db);
        silence.getDynamicObject()->setProperty("maximum", wave_silence_max_db);
        quality.getDynamicObject()->setProperty("minimum", vorbis_quality_min);
        quality.getDynamicObject()->setProperty("maximum", vorbis_quality_max);
        bitrate.getDynamicObject()->setProperty("minimum", int(mp3_bitrates_kbps.front()));
        bitrate.getDynamicObject()->setProperty("maximum", int(mp3_bitrates_kbps.back()));
        juce::Array<var> fields{base, name, field("sampleRateHz", "integer"), choices("range", {"full", "ticks", "section"}),
            field("startTick", "tick", true), field("endTick", "tick", true), field("section", "string", true)};
        if (method == export_tracks) {
            auto capture = choices("effects", {"before", "after", "both"});
            capture.getDynamicObject()->setProperty("default", "after");
            auto channels = field("channels", "ids", true);
            channels.getDynamicObject()->setProperty("maxItems", int(track_export_max_files));
            fields.addArray({capture, channels});
        }
        if (method == export_versions) {
            auto variants = field("variants", "ids", true); // Zero is Original.
            variants.getDynamicObject()->setProperty("maxItems", int(version_export_max_files));
            fields.add(variants);
        }
        fields.addArray({samples, field("dither", "flag", true), tail, silence});
        if (method == export_wav) fields.add(field("solo", "flag", true));
        fields.addArray({file_format, quality, bitrate});
        if (method == export_wav) {
            auto mono = field("mono", "flag", true);
            auto lufs = field("targetLufs", "number", true);
            lufs.getDynamicObject()->setProperty("minimum", wave_target_min_lufs);
            lufs.getDynamicObject()->setProperty("maximum", wave_target_max_lufs);
            lufs.getDynamicObject()->setProperty("prefix", "lufs");
            auto peak = field("targetPeak", "number", true);
            peak.getDynamicObject()->setProperty("minimum", wave_target_min_db);
            peak.getDynamicObject()->setProperty("maximum", wave_target_max_db);
            peak.getDynamicObject()->setProperty("prefix", "peak");
            auto true_peak = field("truePeakCeiling", "number", true);
            true_peak.getDynamicObject()->setProperty("minimum", wave_target_min_db);
            true_peak.getDynamicObject()->setProperty("maximum", wave_target_max_db);
            true_peak.getDynamicObject()->setProperty("prefix", "truePeak");
            fields.addArray({mono, lufs, peak, true_peak});
        }
        return fields;
    }
    case script_run: {
        auto mode = choices("mode", {"check", "read", "preview", "commit"});
        mode.getDynamicObject()->setProperty("default", "preview");
        // Known types, because a worker refuses a desktop whose field types it does not know.
        auto source = field("source", "string"), args = field("args", "string", true);
        for (auto* text : {&source, &args}) text->getDynamicObject()->setProperty("follows", "KJ-SCRIPT 1");
        source.getDynamicObject()->setProperty("maxUtf8Bytes", int(script::max_source_bytes));
        args.getDynamicObject()->setProperty("maxUtf8Bytes", int(script::max_json_bytes));
        return {base, mode, field("seed", "integer", true), field("step", "string", true), field("save", "string", true), field("saved", "string", true),
            source, args};
    }
    case script_status: case script_commit: case script_cancel: case script_release: return {field("runId", "digest")};
    case files_status: case files_cancel: return {field("requestId", "digest")};
    case assets_import_status: case assets_import_cancel: return {field("importId", "digest")};
    case transport_restart_instrument: return {field("channelId", "id"), field("type", "string"), field("generation", "id")};
    case transport_restart_effect: return {field("channelId", "id"), field("slotId", "id"),
        field("type", "string"), field("generation", "id")};
    case transport_seek: return {field("positionTicks", "tick")};
    case transport_pattern_loop: {
        // Zero follows the song again.
        auto tempo = field("milliBpm", "integer", true);
        tempo.getDynamicObject()->setProperty("minimum", 0);
        tempo.getDynamicObject()->setProperty("maximum", int(max_tempo));
        return {field("patternId", "id"), tempo};
    }
    case render_submit: return {
        choices("source", {"revision", "candidate", "revision-stereo", "candidate-stereo",
            "checkpoint-revision", "checkpoint-candidate", "checkpoint-revision-stereo", "checkpoint-candidate-stereo", "run", "run-stereo"}),
        base, field("sampleRateHz", "integer"), choices("range", {"full", "ticks", "section"}),
        field("startTick", "tick", true), field("endTick", "tick", true), field("section", "string", true), field("checkpointId", "digest", true),
        field("runId", "digest", true), field("tracks", "ids", true),
        named_batch(true)};
    case analysis_submit: return {field("renderId", "digest"), field("waveformBins", "integer"),
        choices("range", {"full", "frames", "section"}), field("startFrame", "integer", true), field("endFrame", "integer", true),
        field("section", "string", true),
        field("analyzers", "csv", true), field("bars", "flag", true), field("events", "flag", true), field("compareRenderId", "digest", true),
        field("stems", "ids", true)};
    case analysis_tracks: {
        auto analyzers = field("analyzers", "csv");
        analyzers.getDynamicObject()->setProperty("default", juce::Array<var>{"loudness", "bands"});
        return {base, field("sampleRateHz", "integer"), choices("range", {"full", "ticks", "section"}),
            field("startTick", "tick", true), field("endTick", "tick", true), field("section", "string", true),
            field("barsPerSection", "integer"), analyzers, field("mixOnly", "flag", true), field("tracks", "ids", true), named_batch(true)};
    }
    case analysis_asset: {
        // Frames of the asset itself, which can be longer than a render.
        const auto frame = [](const char* name) {
            auto result = field(name, "integer", true);
            result.getDynamicObject()->setProperty("maximum", static_cast<juce::int64>(max_audio_asset_samples));
            return result;
        };
        return {base, field("assetId", "id"), choices("range", {"full", "frames"}), frame("startFrame"), frame("endFrame"),
            field("summary", "flag", true), field("phraseOffset", "integer", true),
            field("cuts", "flag", true), field("cutOffset", "integer", true)};
    }
    case analysis_fit: {
        auto tempo = field("milliBpm", "integer");
        tempo.getDynamicObject()->setProperty("default", 0);
        tempo.getDynamicObject()->setProperty("minimum", 0);
        tempo.getDynamicObject()->setProperty("maximum", int(max_tempo));
        return {base, field("regionId", "id"), tempo, field("tracks", "ids", true)};
    }
    case analysis_fit_candidates: {
        auto tempo = field("milliBpm", "integer");
        tempo.getDynamicObject()->setProperty("default", 0);
        tempo.getDynamicObject()->setProperty("minimum", 0);
        tempo.getDynamicObject()->setProperty("maximum", int(max_tempo));
        auto assets = field("assets", "ids");
        assets.getDynamicObject()->setProperty("maxItems", int(fit_max_candidates));
        return {base, field("positionTicks", "tick"), tempo, assets, field("tracks", "ids", true)};
    }
    case bounce_submit: {
        // An empty name follows the name of the channel.
        auto name = field("name", "string");
        name.getDynamicObject()->setProperty("default", "");
        return {base, field("channelId", "id"), name, field("sampleRateHz", "integer"), choices("range", {"full", "ticks", "section"}),
            field("startTick", "tick", true), field("endTick", "tick", true), field("section", "string", true),
            field("items", "ids", true), field("beforeEffects", "flag", true), field("cutTail", "flag", true),
            field("assetOnly", "flag", true), field("muteOriginal", "flag", true), field("keepVariant", "id", true)};
    }
    case bounce_status: case bounce_cancel: return {field("jobId", "digest")};
    default:
        if ((method >= render_status && method <= render_release) || (method >= analysis_status && method <= analysis_release))
            return {field("jobId", "digest")};
        return {};
    }
}

inline var methods_for(unsigned scopes, std::size_t first, std::size_t end = std::size(methods), bool routing = false) {
    juce::Array<var> live_methods;
    for (const auto& method : std::span(methods).subspan(first, end - first)) {
        const auto bit = scope_for(method.permission);
        const auto index = static_cast<Method>(&method - methods);
        if ((index == transport_restart_effect || index == transport_restart_instrument) && !routing) continue;
        auto entry = object({{"name", method.name}, {"permission", method.permission},
            {"parameters", method.parameters}, {"fields", method_fields(index)}, {"granted", !bit || (scopes & bit) != 0}});
        if (method.query_kind) entry.getDynamicObject()->setProperty("queryKind", method.query_kind);
        if ((index >= commit && index <= redo) || index == script_run || index == script_commit) entry.getDynamicObject()->setProperty("sequence", "write");
        if (index >= transport_play && index <= transport_restart_instrument) entry.getDynamicObject()->setProperty("sequence", "runtime");
        if (index == render_submit || index == analysis_submit || index == analysis_tracks || index == analysis_asset || index == analysis_fit || index == analysis_fit_candidates || index == bounce_submit) entry.getDynamicObject()->setProperty("sequence", "audio");
        if (std::string_view(method.name) == "transport.seek")
            entry.getDynamicObject()->setProperty("position", object({{"type", "integer"}, {"unit", "project-tick"},
                {"minimum", 0}, {"maximum", tick_value({max_tick})}}));
        live_methods.add(entry);
    }
    return live_methods;
}

inline juce::Array<var> history_catalog(unsigned scopes) {
    juce::Array<var> operations;
    for (const auto& op : history_operations)
        operations.add(object({{"name", op.name}, {"permission", op.permission}, {"mutation", op.mutation},
            {"granted", (scopes & scope_for(op.permission)) != 0}, {"fields", op.fields},
            {"fieldSchema", history_fields(op)}, {"requiresToken", std::string_view(op.name) != "context"}}));
    return operations;
}

inline juce::Array<var> render_profiles() { return {"reference-mono", "production-stereo"}; }

} // namespace kj::ui::live_methods
