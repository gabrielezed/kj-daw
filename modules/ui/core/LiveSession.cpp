#include "LiveSession.hpp"
#include "LiveMethods.hpp"

#include <kj/child_process.hpp>
#include "../transport/Transport.hpp"
#include "../workspace/AudioImport.hpp"

#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/atomic_file.hpp>
#include <kj/output_name.hpp>
#include <kj/records.hpp>
#include <kj/song_versions.hpp>
#include <kj/project_diff.hpp>
#include <kj/combine.hpp>
#include <kj/project_plan.hpp>
#include <kj/queries.hpp>
#include <kj_build_identity.hpp>
#include <kj/media_services.hpp>
#include <juce_events/juce_events.h>

#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <future>
#include <set>
#include <sstream>
#include <string>

namespace kj::ui {
namespace {
using juce::var;
using namespace live_methods;
using namespace std::chrono_literals;
constexpr unsigned protocol = 1;
// ADR-060: what device types may take of a 2 MiB reply. Discovery also holds operations and methods, and a track
// page holds its tracks.
constexpr std::size_t discovery_device_budget = 1536 * 1024;
constexpr std::size_t page_device_budget = 1024 * 1024;
constexpr std::size_t creation_limit = 8192;
constexpr std::size_t request_limit = 70 * 1024; // A script may use the larger limit of the pipe.

struct LiveError { const char* code; std::string message; const char* reason{}; var details{}; };

var utf8(const std::string& text) { return juce::String::fromUTF8(text.data(), static_cast<int>(text.size())); }

bool opaque_id(std::string_view value) {
    return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool same_ticket(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    unsigned difference{};
    for (std::size_t i = 0; i < left.size(); ++i)
        difference |= static_cast<unsigned>(left[i] ^ right[i]);
    return difference == 0;
}

var failure(std::uint64_t id, std::string_view code, const char* message, const char* reason = nullptr,
            const var& details = {}) {
    auto error = object({{"code", juce::String(std::string(code))}, {"message", juce::String::fromUTF8(message)}});
    if (reason) error.getDynamicObject()->setProperty("reason", reason);
    if (!details.isVoid()) error.getDynamicObject()->setProperty("details", details);
    return object({{"protocol", int(protocol)}, {"id", id ? number(id) : var{}}, {"ok", false},
        {"error", error}});
}

// Adds which command of the batch failed, and the field when one could not be read.
var failure(std::uint64_t id, const Error& source, std::span<const Command> commands = {}) {
    const auto error = locate_error(source, commands);
    var details;
    if (error.fault && !error.fault->operation.empty()) {
        details = object({{"command", static_cast<int>(error.fault->index)}, {"operation", utf8(error.fault->operation)}});
        auto& fields = *details.getDynamicObject();
        if (!error.fault->field.empty()) {
            fields.setProperty("field", utf8(error.fault->field));
            if (!error.fault->expected.empty()) fields.setProperty("expected", utf8(error.fault->expected));
        }
        if (!error.fault->received.empty()) fields.setProperty("received", utf8(error.fault->received));
    }
    return failure(id, code_name(error.code), error.what(), nullptr, details);
}

var limit_details(const std::string& limit, const std::string& actual, const std::string& maximum,
                  const std::optional<RenderLimitError::Fit>& fits = {}) {
    auto details = object({{"limit", juce::String(limit)}, {"actual", juce::String(actual)}, {"maximum", juce::String(maximum)}});
    if (fits) details.getDynamicObject()->setProperty("longestRange",
        object({{"startTick", static_cast<juce::int64>(fits->start)}, {"endTick", static_cast<juce::int64>(fits->end)}}));
    return details;
}

var success(std::uint64_t id, var result) {
    return object({{"protocol", int(protocol)}, {"id", number(id)}, {"ok", true}, {"result", result}});
}

// #118: which file of an import request failed, by its zero-based position.
std::string import_file_label(std::size_t index, const std::string& path) {
    return "file " + std::to_string(index) + " (" + path + "): ";
}

// #227: every file that cannot be imported, so that one answer is enough to correct them all. `file` and `path` name the
// first one, as they did when the check stopped there.
struct ImportProblem {
    std::size_t index;
    std::string path;
    const char* code;
    std::string message;
};
LiveError refuse_files(std::span<const ImportProblem> problems, std::size_t total) {
    juce::Array<var> files;
    std::string message;
    if (problems.size() > 1)
        message = std::to_string(problems.size()) + " of " + std::to_string(total) + " files cannot be imported. ";
    for (const auto& problem : problems) {
        files.add(object({{"file", static_cast<int>(problem.index)}, {"path", utf8(problem.path)},
            {"code", problem.code}, {"message", utf8(problem.message)}}));
        if (&problem != &problems.front()) message += "; ";
        message += import_file_label(problem.index, problem.path) + problem.message;
    }
    const auto& first = problems.front();
    return {first.code, std::move(message), nullptr,
            object({{"file", static_cast<int>(first.index)}, {"path", utf8(first.path)}, {"files", files}})};
}

var serialize_ids(const auto& ids) {
    juce::Array<var> values;
    values.ensureStorageAllocated(static_cast<int>(ids.size()));
    for (const auto id : ids) {
        if constexpr (requires { id.value; }) values.add(number(id.value));
        else values.add(number(id));
    }
    return values;
}

template<class Items, class Convert>
var page(Revision revision, const Items& items, std::size_t offset, std::size_t limit, Convert convert) {
    if (offset > items.size() || limit == 0 || limit > page_limit)
        throw Error(ErrorCode::invalid, "Invalid page range");
    juce::Array<var> values;
    const auto count = std::min(limit, items.size() - offset);
    for (std::size_t i = offset; i < offset + count; ++i) values.add(convert(items[i]));
    return object({{"revision", number(revision)}, {"items", values},
        {"total", int(items.size())}, {"nextOffset", offset + count < items.size() ? var(int(offset + count)) : var{}}});
}

unsigned parse_scopes(std::string_view fields) {
    unsigned scopes{};
    for (;;) {
        const auto comma = fields.find(',');
        const auto bit = scope_for(fields.substr(0, comma));
        if (!bit || (scopes & bit)) throw Error(ErrorCode::invalid, "Invalid or duplicate permission");
        scopes |= bit;
        if (comma == std::string_view::npos) break;
        fields.remove_prefix(comma + 1);
    }
    if (((scopes & project_write) && !(scopes & project_read)) ||
        ((scopes & transport_control) && !(scopes & transport_read)) ||
        ((scopes & audio_render_scope) && !(scopes & project_read)))
        throw Error(ErrorCode::invalid, "Write and render require project.read, and transport control requires transport.read");
    if (((scopes & (scope_for("history.checkpoint") | scope_for("history.manage") | scope_for("history.restore"))) &&
         !(scopes & scope_for("history.read"))) ||
        ((scopes & scope_for("history.read")) && !(scopes & project_read)) ||
        ((scopes & scope_for("history.restore")) && !(scopes & project_write)))
        throw Error(ErrorCode::invalid, "History requires project.read and history.read, restore also requires project.write");
    if ((scopes & scope_for("assets.import")) && !(scopes & project_write))
        throw Error(ErrorCode::invalid, "Asset import requires project.write and project.read");
    if ((scopes & (scope_for("project.save") | scope_for("audio.export"))) && !(scopes & project_read))
        throw Error(ErrorCode::invalid, "Save and audio export require project.read");
    if ((scopes & scope_for("presets.manage")) && !(scopes & project_read))
        throw Error(ErrorCode::invalid, "Presets require project.read");
    if ((scopes & (scope_for("library.read") | scope_for("library.add"))) && !(scopes & project_read))
        throw Error(ErrorCode::invalid, "The sample library requires project.read");
    return scopes;
}

// A permission error names the missing scope in its message and, additively, in details.required with the
// scopes the grant holds in details.granted, so an agent can request everything it needs in one approval.
LiveError missing_scope(const char* scope, unsigned granted, std::string message = {}) {
    if (message.empty()) message = std::string("The required permission was not granted: ") + scope;
    return {"permission", std::move(message), nullptr, object({{"required", scope}, {"granted", scope_list(granted)}})};
}

// ADR-115: a project that takes a sound of the library shows which sounds the musician keeps, so that needs its permission.
// A preset that keeps its sound does the same (ADR-121).
bool uses_library(const Command& command, const PresetLibrary& presets) {
    if (std::holds_alternative<AddLibrarySound>(command)) return true;
    const auto* device = std::get_if<ApplyDevicePreset>(&command);
    const auto* insert = std::get_if<ApplyInsertPreset>(&command);
    if (!device && !insert) return false;
    try { return !presets.info(device ? device->preset : insert->preset).sounds.empty(); }
    catch (const Error&) { return false; } // The edit says what is wrong with the preset.
}
void require_library(std::span<const Command> commands, unsigned granted, const PresetLibrary& presets) {
    if (!(granted & scope_for("library.read")) &&
        std::ranges::any_of(commands, [&](const Command& command) { return uses_library(command, presets); }))
        throw missing_scope("library.read", granted, "Using a sound of the library requires library.read");
}

// The KJ that answers, for a message about two builds that do not fit.
juce::String product_build() {
    auto* app = juce::JUCEApplicationBase::getInstance();
    const auto commit = juce::String(KJ_BUILD_COMMIT).substring(0, 7);
    return (app ? app->getApplicationVersion() : juce::String("unknown")) + " (" + commit + ")";
}

// Of the time that the audio callback has, with one decimal.
double load_percent(float share) { return std::round(1000.0 * share) / 10.0; }

// 2: select and open keep the session, its grants and undo (ADR-120).
constexpr int history_version = 2;

// Make extension compatibility decidable before a request for musician consent.
var with_versions(var data) {
    auto& out = *data.getDynamicObject();
    for (const auto* key : {"timingVersion", "productionVersion", "deviceVersion", "assetVersion",
                            "patternVersion", "routingVersion", "hostingVersion", "editorVersion", "methodSchemaVersion", "scriptVersion"})
        out.setProperty(key, 1);
    out.setProperty("historyVersion", history_version);
    return data;
}

var discovery(unsigned scopes, const DeviceCatalog& devices, Discovery profile) {
    std::ostringstream stream;
    write_discovery(stream, devices, profile, discovery_device_budget);
    auto schema = juce::JSON::parse(juce::String(stream.str()));
    schema["access"].getDynamicObject()->setProperty("liveSession", true);
    schema.getDynamicObject()->setProperty("live",
        with_versions(object({{"protocol", int(protocol)}, {"maxBatch", int(batch_limit)}, {"maxCreated", int(creation_limit)},
                              {"pageLimit", page_limit}, {"methods", methods_for(scopes, 0, std::size(methods), profile == Discovery::routing)},
                              {"notifications", "revision polling"}})));
    return schema;
}

var describe_render(const RenderDescription& render) {
    auto source = object({{"kind", render.candidate.empty() ? "revision" : "transaction-candidate"},
        {"session", juce::String(render.session)}, {"baseRevision", number(render.base_revision)}});
    if (!render.checkpoint.empty()) {
        source.getDynamicObject()->setProperty("checkpoint", juce::String(render.checkpoint));
        if (render.candidate.empty()) source.getDynamicObject()->setProperty("kind", "checkpoint");
    }
    if (render.candidate.empty() && render.checkpoint.empty()) source.getDynamicObject()->setProperty("revision", number(render.base_revision));
    else if (!render.candidate.empty()) source.getDynamicObject()->setProperty("candidateId", juce::String(render.candidate));
    const auto stereo = render.channels == 2;
    auto result = object({{"source", source}, {"renderer", object({{"name", stereo ? "native-stereo" : "reference-sine"}, {"version", 1}})},
        {"format", object({{"sampleRateHz", int(render.sample_rate)}, {"channels", int(render.channels)}, {"samples", "pcm16"}})},
        {"range", object({{"startTick", tick_value(render.ticks.start)}, {"endTick", tick_value(render.ticks.end)},
            {"absoluteStartFrame", number(render.start_frame)}, {"frameCount", number(render.frames)},
            {"milliBpm", int(render.milli_bpm)}, {"ticksPerQuarter", int(ticks_per_quarter)},
            {"initialMilliBpm", int(render.initial_milli_bpm)}, {"variableTempo", render.variable_tempo},
            {"durationSeconds", static_cast<double>(render.frames) / render.sample_rate}})},
        {"scheduledNoteFrames", number(render.scheduled_note_frames)},
        {"compensationFrames", number(render.compensation_frames)},
        {"effectTailFrames", number(render.effect_tail_frames)}, {"effectTailTruncated", render.effect_tail_truncated},
        {"wholeRenderPreClampOverRangeSamples", number(render.over_range_samples)}});
    if (stereo) {
        result["format"].getDynamicObject()->setProperty("layout", "left-right-interleaved");
        result.getDynamicObject()->setProperty("sampleCount", number(render.frames * render.channels));
        result.getDynamicObject()->setProperty("preClampOverRangeByChannel",
            object({{"left", number(render.left_over_range)}, {"right", number(render.right_over_range)}}));
    }
    if (!render.tracks.empty()) {
        juce::Array<var> chosen_tracks;
        for (const auto& chosen : render.tracks)
            chosen_tracks.add(object({{"id", number(chosen.id.value)}, {"name", utf8(chosen.name)}}));
        result.getDynamicObject()->setProperty("tracks", chosen_tracks);
    }
    return result;
}

void describe_channel(juce::DynamicObject& out, const SignalAnalysis& a, unsigned requested_bins) {
    out.setProperty("measurements", object({{"peakLinear", a.peak}, {"rmsLinear", a.rms},
        {"peakDbfs", a.peak_dbfs ? var(*a.peak_dbfs) : var{}}, {"rmsDbfs", a.rms_dbfs ? var(*a.rms_dbfs) : var{}},
        {"silence", a.peak == 0}, {"peakFrame", a.peak == 0 ? var{} : number(a.peak_frame)},
        {"postClampSaturationSamples", number(a.saturation_samples)}}));
    if (requested_bins) {
        juce::Array<var> bins;
        for (const auto& bin : a.waveform)
            bins.add(object({{"startFrame", number(bin.frames.start)}, {"endFrame", number(bin.frames.end)},
                {"min", bin.minimum}, {"max", bin.maximum}}));
        out.setProperty("waveform", object({{"requestedBins", int(requested_bins)},
            {"effectiveBins", bins.size()}, {"bins", bins}}));
    }
}

// ANALYSIS-001: analyzer IDs, versions, stereo requirement and measures with units, from the analyzer table.
var listening_discovery() {
    std::ostringstream out;
    write_listening_analyzers(out);
    return juce::JSON::parse(juce::String::fromUTF8(out.str().c_str()));
}

var describe_job(const AudioJobInfo& job, bool include_result = false) {
    constexpr std::array states{"queued", "running", "completed", "failed", "cancelled", "expired"};
    auto result = object({{"jobId", juce::String(job.id)}, {"kind", job.kind == AudioJobKind::render ? "render" : "analysis"},
        {"state", states[static_cast<std::size_t>(job.state)]}, {"queueMicros", number(job.queue_us)},
        {"runMicros", number(job.run_us)}});
    auto* out = result.getDynamicObject();
    if (job.phase_job || job.progress_permille) {
        out->setProperty("progress", static_cast<double>(job.progress_permille) / 1000.0);
        out->setProperty("progressPermille", int(job.progress_permille));
    }
    if (job.phase_job) out->setProperty("phaseRevision", number(job.phase_revision));
    if (!job.error.empty()) {
        auto error = object({{"code", juce::String(job.error)},
            {"message", juce::String::fromUTF8(job.error_message.c_str())}});
        if (!job.error_limit.empty()) error.getDynamicObject()->setProperty("details",
            limit_details(job.error_limit, job.error_actual, job.error_maximum, job.error_fits));
        out->setProperty("error", error);
    }
    if (!job.render_id.empty()) out->setProperty("renderId", juce::String(job.render_id));
    if (!job.compare_render_id.empty()) out->setProperty("compareRenderId", juce::String(job.compare_render_id));
    if (!include_result || job.state != AudioJobState::completed) return result;
    if (job.render) out->setProperty("render", describe_render(*job.render));
    if (job.sample) {
        auto source = object({{"kind", job.sample->region.value ? "region" : job.sample->asset.value ? "asset" : "candidates"},
            {"session", juce::String(job.sample->session)}, {"revision", number(job.sample->base_revision)}});
        if (job.sample->asset.value) source.getDynamicObject()->setProperty("assetId", number(job.sample->asset.value));
        if (job.sample->region.value) source.getDynamicObject()->setProperty("regionId", number(job.sample->region.value));
        out->setProperty("source", source);
    }
    const auto listening = [&] {
        if (job.listening) out->setProperty(juce::String(std::string(job.listening_key)),
                                            juce::JSON::parse(juce::String::fromUTF8(job.listening->c_str())));
    };
    if (job.phase) {
        std::ostringstream text;
        write_phase_result(text, *job.phase);
        out->setProperty("phase", juce::JSON::parse(juce::String::fromUTF8(text.str().c_str())));
        return result;
    }
    if (!job.analysis) {
        listening();
        return result;
    }

    const auto& a = *job.analysis;
    const auto absolute = job.render->start_frame;
    out->setProperty("algorithm", object({{"name", "pcm16-time-domain"}, {"version", 1}}));
    const auto frame_count = a.frames.end - a.frames.start;
    auto range = object({{"startFrame", number(a.frames.start)}, {"endFrame", number(a.frames.end)},
        {"absoluteStartFrame", number(absolute + a.frames.start)}, {"absoluteEndFrame", number(absolute + a.frames.end)},
        {"sampleCount", number(frame_count * job.render->channels)}});
    if (job.right_analysis) {
        range.getDynamicObject()->setProperty("frameCount", number(frame_count));
        auto left = object({{"channel", 0}, {"label", "left"}});
        auto right = object({{"channel", 1}, {"label", "right"}});
        describe_channel(*left.getDynamicObject(), a, job.requested_bins);
        describe_channel(*right.getDynamicObject(), *job.right_analysis, job.requested_bins);
        out->setProperty("channelMeasurements", juce::Array<var>{left, right});
    } else {
        range.getDynamicObject()->setProperty("channel", 0);
        describe_channel(*out, a, job.requested_bins);
    }
    out->setProperty("range", range);
    listening();
    return result;
}

var musical_location(const MusicalPosition& location) {
    return object({{"bar", tick_value({location.bar})}, {"beat", tick_value({location.beat})},
        {"beatTick", tick_value({location.beat_tick})}, {"barStart", tick_value(location.bar_start)},
        {"barEnd", tick_value(location.bar_end)}, {"numerator", int(location.meter.numerator)},
        {"denominator", int(location.meter.denominator)}});
}

// Loads discovered plug-in types that a batch adds or assigns, as choosing them in the desktop does.
// A type nothing offers is left for the command's own validation to reject.
const std::string* named_device(const Command& command) {
    if (const auto* insert = std::get_if<AddInsert>(&command)) return &insert->type;
    if (const auto* assign = std::get_if<AssignInstrument>(&command)) return &assign->type;
    if (const auto* made = std::get_if<AddInstrumentFromItem>(&command)) return &made->type;
    return nullptr;
}

void load_offered(WorkspaceState& state, std::span<const Command> commands) {
    for (const auto& command : commands)
        if (const auto* type = named_device(command)) state.offers.ensure(state.devices, *type);
}

// What the musician has selected, with at most `most` notes and clips.
ValueMap selection_fields(const WorkspaceState& state, std::size_t most) {
    const auto& selected = state.selection;
    const auto ids = [&](const auto& set) {
        ValueList list;
        for (const auto id : set) {
            if (list.size() == most) break;
            list.push_back({id.value});
        }
        return Value{std::move(list)};
    };
    const auto* source = selected.editing(*state.view.project).source;
    return {{"trackId", {selected.track.value}}, {"clipId", {selected.clip.value}}, {"clipIds", ids(selected.clips)},
        {"noteIds", ids(selected.notes)}, {"patternId", {selected.pattern.value}}, {"patternLaneId", {selected.pattern_lane.value}},
        {"patternPlacementId", {selected.pattern_placement.value}}, {"sourceId", {source ? source->id.value : 0}},
        {"truncated", {selected.notes.size() > most || selected.clips.size() > most}}};
}

ValueMap offer_fields(const DeviceOffer& offer, const DeviceCatalog& devices) {
    return {{"type", {offer.type}}, {"name", {offer.name}}, {"publisher", {offer.publisher}},
        {"kind", {std::string(offer.instrument ? "instrument" : "effect")}}, {"loaded", {DeviceOffers::loaded(devices, offer.type)}}};
}

var name_map(const BatchNames& names) {
    auto result = object({});
    for (const auto& [name, id] : names) result.getDynamicObject()->setProperty(juce::Identifier(juce::String(name)), number(id));
    return result;
}

var revision_changes(const WorkspaceState& state, Revision since, const DiffPage& page) {
    std::ostringstream out;
    write_revision_changes(out, since, state.view.revision, state.past(since).get(), *state.view.project, page);
    return juce::JSON::parse(juce::String::fromUTF8(out.str().c_str()));
}

// Agents see what the musician listens to, although Solo moves no revision.
var soloed_tracks(const Project& project) {
    juce::Array<var> tracks;
    for (const auto& track : project.tracks)
        if (track.mix.solo) tracks.add(number(track.id.value));
    return tracks;
}

var multicore_status(const Transport& transport) {
    const auto status = transport.multicore_status();
    return object({{"enabled", status.enabled}, {"workers", int(status.workers)},
        {"scheduledBlocks", number(status.scheduledBlocks)}, {"serialBlocks", number(status.serialBlocks)},
        {"deadlineFallbacks", number(status.deadlineFallbacks)}, {"deadlineMisses", number(status.deadlineMisses)},
        {"helperNodes", number(status.helperNodes)}, {"callerNodes", number(status.callerNodes)},
        {"priorityFailures", int(status.priorityFailures)}});
}

var runtime_status(const Transport& transport, const WorkspaceState& state, const std::string& session) {
    const auto& snapshot = state.view;
    const auto position = transport.observation();
    const auto clock = transport.clock(state.elapsed(), state.meter());
    constexpr std::array loop_sources{"playhead", "placement", "initial", "chosen"};
    const auto& loop = transport.loop_tempo();
    constexpr std::array modes{"stopped", "playing", "paused", "ended"};
    constexpr std::array recording_states{"idle", "preparing", "recording", "finishing"};
    constexpr std::array recording_modes{"free", "punch", "loop"};
    const auto scope = transport.recording_plan();
    const bool ranged = scope.mode != RecordingMode::free;
    return object({{"session", juce::String(session)}, {"revision", number(snapshot.revision)},
        {"state", modes[static_cast<std::size_t>(position.mode)]}, {"generation", number(position.generation)},
        {"patternId", number(transport.pattern_context().value)}, {"looping", transport.pattern_context().value != 0},
        {"positionTicks", tick_value(position.tick)}, {"positionSource", position.processed ? "processed" : "requested"},
        {"ticksPerQuarter", int(ticks_per_quarter)}, {"extentTicks", tick_value(transport.project_extent())},
        {"milliBpm", int(clock.milli_bpm)}, {"effectiveMilliBpm", int(clock.milli_bpm)},
        {"loopTempoSource", loop ? var(loop_sources[static_cast<std::size_t>(loop->source)]) : var{}},
        {"initialMilliBpm", int(snapshot.project->initial_tempo())}, {"variableTempo", snapshot.project->tempos.size() > 1},
        {"musicalPosition", musical_location(clock.location)}, {"planAvailable", transport.plan_ready()},
        {"preparation", transport.preparation_status()}, {"pendingPlay", transport.pending_play()},
        {"requestedGeneration", number(transport.requested_generation())},
        {"editorPending", state.editor_pending()}, {"parameterPreview", transport.parameter_preview()},
        {"activeRevision", number(transport.active_revision())},
        {"activeGeneration", number(transport.active_generation())},
        {"deviceGeneration", number(transport.output_generation())},
        {"unavailableInstrumentTracks", static_cast<int>(transport.unavailable_tracks())},
        {"latencyFrames", number(transport.latency_status().latency)},
        {"compensation", transport.latency_status().state},
        {"elapsedMillis", static_cast<juce::int64>(clock.milliseconds)},
        {"recording", object({{"state", recording_states[static_cast<std::size_t>(transport.recording_state())]},
            {"originTicks", tick_value(transport.recording_origin())}, {"frames", number(transport.recorded_frames())},
            {"metronome", transport.metronome.load()}, {"countIn", transport.count_in},
            {"mode", recording_modes[static_cast<std::size_t>(transport.recording() ? scope.mode : transport.recording_mode)]},
            {"startTicks", ranged ? var(tick_value(scope.from)) : var{}}, {"endTicks", ranged ? var(tick_value(scope.to)) : var{}},
            {"pass", number(transport.recording_pass())}})},
        {"multicore", multicore_status(transport)},
        {"error", transport.playback_failed() ? var("plan") : transport.device_status().failed ? var("device") : var{}}});
}
} // namespace

struct LiveSession::Request {
    std::string raw, session, credential, label;
    std::uint64_t id{}, parent{};
    Revision base{};
    std::size_t offset{}, count{};
    std::uint32_t pid{};
    Method method{};
    unsigned scopes{};
    Tick position{};
    std::optional<unsigned> loop_tempo;
    unsigned sample_rate{};
    std::uint64_t slot{}, instance_generation{};
    std::optional<std::uint64_t> channel_filter;
    std::optional<std::string> step;
    std::string device_operation, device_arguments, device_filter, device_text, preset;
    std::vector<Command> commands;
    struct ImportFile { std::string path, name; };
    static ImportFile read_import_file(Record& record) {
        ImportFile file;
        file.path = record.name();
        file.name = record.name();
        if (file.path.empty() || file.path.size() > 512)
            throw Error(ErrorCode::invalid, "Audio import path must be between 1 and 512 UTF-8 bytes");
        if (!valid_name(file.name)) throw Error(ErrorCode::invalid, "Invalid audio asset name");
        return file;
    }
    std::vector<ImportFile> import_files;
    bool candidate{};
    RenderConfig render_config;
    TrackExportOptions track_options; // `wave` also holds the choices of export.wav and export.versions.
    std::vector<VariantId> versions; // Of export.versions.
    AnalysisConfig analysis_config;
    ListeningRequest listening;
    ListeningTableRequest table;
    std::vector<TrackId> stem_tracks;
    AudioAssetId asset;
    std::optional<SamplePage> phrases, cuts;
    FitRequest fit;
    FitCandidatesRequest fit_candidates_req;
    PhaseRequest phase_request;
    std::string phase_range_kind, phase_section;
    ChannelRenderRequest bounce;
    RenderPlacement placement;
    std::optional<std::string> section; // Named range, resolved against the project that is rendered.
    std::string audio_id, checkpoint, action, token, name_arg, destination;
    std::vector<std::string> take;
    std::string document;    // A project description.
    std::string named_batch; // An edit whose names need the project to resolve.
    BatchNames names;
    const HistoryOperation* operation{};
    script::Request script;
    bool publish{}; // The script commits its own result.
    bool brief{};   // A short receipt.
    ItemInstrumentRequest item;
    LibraryFilter library;
    std::string sound, tag; // Of the library
    unsigned granted{}; // The scopes of the client, once it is known.

    bool writing() const { return method >= plan_document && method <= redo; }
    bool describes() const { return method == plan_document || method == apply_document; }
    bool replayable() const {
        return (method >= commit && method <= redo) || (operation && operation->mutation) || method == script_run || method == script_commit;
    }
    bool scripting() const { return method >= script_run && method <= script_release; }

    // The byte counts of the source and of its JSON arguments, then both texts as they are.
    void read_script(std::istream& input) {
        std::string line;
        if (!read_record(input, line) || line != "KJ-SCRIPT 1") throw Error(ErrorCode::format, "This request holds no script. An older kj-mcp sends it so. "
            "Close the client completely, open it again, and use the kj-mcp that came with this KJ");
        if (!read_record(input, line)) throw Error(ErrorCode::format, "Missing script sizes");
        Record sizes(line);
        const auto source = sizes.integer<std::size_t>(), args = sizes.integer<std::size_t>();
        sizes.end();
        if (source > script::max_source_bytes || args > script::max_json_bytes)
            throw Error(ErrorCode::limit, "A script and its arguments hold at most 64 KiB each");
        const std::string body(std::istreambuf_iterator<char>(input), {});
        if (body.size() != source + args) throw Error(ErrorCode::format, "The script sizes do not match its text");
        script.source = body.substr(0, source);
        if (args) script.args = read_json(std::string_view(body).substr(source));
    }

    static std::vector<TrackId> read_tracks(Record& record, std::size_t limit) { return read_tracks(record.word(), limit); }
    static std::vector<TrackId> read_tracks(const std::string& word, std::size_t limit) {
        std::vector<TrackId> tracks;
        std::istringstream list(word);
        for (std::string item; std::getline(list, item, ',');) {
            Record field(item);
            const TrackId track{field.integer<std::uint64_t>()};
            field.end();
            if (std::ranges::find(tracks, track) != tracks.end()) throw Error(ErrorCode::invalid, "Duplicate track");
            if (tracks.size() == limit) throw Error(ErrorCode::limit, "Too many tracks");
            tracks.push_back(track);
        }
        if (tracks.empty()) throw Error(ErrorCode::format, "Expected track IDs");
        return tracks;
    }

    [[noreturn]] static void refuse_batch_size() {
        throw Error(ErrorCode::limit, "Live batches require between 1 and 64 commands");
    }

    // Turns names into the IDs that the commands before them will create.
    void resolve_names(const PreviewBatch& preview_batch, const PresetLibrary& presets) {
        if (named_batch.empty()) return;
        auto resolved = read_named_batch(named_batch, [&](std::span<const Command> before) {
            require_library(before, granted, presets);
            return preview_batch(before);
        });
        require_library(resolved.commands, granted, presets);
        if (resolved.commands.size() > batch_limit) refuse_batch_size();
        commands = std::move(resolved.commands);
        names = std::move(resolved.names);
        named_batch.clear();
    }

    void read_tick_range(Record& record) {
        const auto range = record.word();
        if (range == "ticks")
            render_config.range = TickRange{{record.integer<std::int64_t>()}, {record.integer<std::int64_t>()}};
        else if (range == "section") section = record.name();
        else if (range != "full") throw Error(ErrorCode::invalid, "Invalid render range type");
    }

    static std::string next_word(Record& record) { return record.more() ? record.word() : std::string{}; }

    // Where to capture, then optional track and group IDs. Returns the word after them, which never starts with a digit.
    std::string read_track_choices(Record& record) {
        const auto effects = record.word();
        if (effects != "before" && effects != "after" && effects != "both")
            throw Error(ErrorCode::invalid, "Choose before, after or both effects captures");
        track_options.before = effects != "after";
        track_options.after = effects != "before";
        const auto word = next_word(record);
        if (word.empty() || word.front() < '0' || word.front() > '9') return word;
        for (const auto channel : read_tracks(word, track_export_max_files)) track_options.channels.push_back(channel.value);
        return next_word(record);
    }

    // Optional variant IDs, where zero is Original. Returns the word after them.
    std::string read_version_choices(Record& record) {
        const auto word = next_word(record);
        if (word.empty() || word.front() < '0' || word.front() > '9') return word;
        std::istringstream list(word);
        for (std::string id; std::getline(list, id, ',');) {
            if (versions.size() == version_export_max_files) throw Error(ErrorCode::limit, "Too many versions");
            Record value(id);
            versions.push_back({value.integer<std::uint64_t>()});
            value.end();
        }
        return next_word(record);
    }

    // Optional words in a fixed order: sample format, dither, tail, its threshold after trim, solo, file format and quality.
    void read_wave_options(Record& record, std::string word) {
        auto& wave_options = track_options.wave;
        wave_options.measure = true;
        bool set_samples{};
        const auto next = [&] { word = next_word(record); };
        if (word.starts_with("pcm") || word.starts_with("float")) {
            wave_options.samples = parse_wave_samples(word);
            set_samples = true;
            next();
        }
        if (word == "dither") {
            wave_options.dither = true;
            next();
        }
        const auto take_solo = [&] {
            if (word != "solo") return false;
            wave_options.solo = true;
            next();
            return true;
        };
        const auto is_file_format = [](std::string_view token) {
            return token == "wav" || token == "flac" || token == "ogg" || token == "mp3";
        };
        const auto number_token = [](std::string_view token) {
            return token.starts_with('-') || (!token.empty() && token.front() >= '0' && token.front() <= '9');
        };
        if (!take_solo() && !word.empty() && !number_token(word) && !is_file_format(word)) {
            wave_options.tail = parse_wave_tail(word);
            next();
            if (wave_options.tail == WaveTail::trim && number_token(word)) {
                Record value(word);
                wave_options.silence_db = value.integer<int>();
                value.end();
                next();
            }
            take_solo();
        }
        if (is_file_format(word)) {
            wave_options.format = parse_audio_file_format(word);
            next();
            if (number_token(word)) {
                Record value(word);
                if (wave_options.format == AudioFileFormat::mp3) wave_options.bitrate_kbps = value.integer<unsigned>();
                else wave_options.quality = value.integer<int>();
                value.end();
                next();
            }
        }
        if (number_token(word))
            throw Error(ErrorCode::invalid, "silenceDb requires tail trim, quality requires fileFormat ogg, and bitrateKbps requires fileFormat mp3");
        if (!word.empty()) throw Error(ErrorCode::format, "Unexpected export option");
        if (set_samples && wave_options.format == AudioFileFormat::ogg)
            throw Error(ErrorCode::invalid, "OGG Vorbis ignores sampleFormat; omit it and use quality 0 to 10");
        if (set_samples && wave_options.format == AudioFileFormat::mp3)
            throw Error(ErrorCode::invalid, "MP3 ignores sampleFormat; omit it and use bitrateKbps 128, 192, 256 or 320");
        validate_wave_options(wave_options, true);
    }

    void parse() {
        if (raw.find('\0') != std::string::npos) throw Error(ErrorCode::format, "Embedded NUL");
        std::istringstream input(raw);
        std::string line;
        if (!read_record(input, line)) throw Error(ErrorCode::format, "Missing request header");
        Record header(line);
        if (header.word() != "KJ-LIVE") throw Error(ErrorCode::format, "Unknown request signature");
        const auto version = header.integer<unsigned>();
        id = header.integer<std::uint64_t>();
        if (!id) throw Error(ErrorCode::format, "Request ID must be positive");
        if (version != protocol) throw Error(ErrorCode::version, "Unsupported live protocol version");
        const auto name = header.word();
        const auto found = std::ranges::find(methods, name, &MethodInfo::name);
        if (found == std::end(methods)) throw LiveError{"method", "Unknown live method"};
        method = static_cast<Method>(found - methods);
        if (method != script_run && raw.size() > request_limit) throw Error(ErrorCode::limit, "Frame exceeds the protocol size limit");
        session = header.word();
        credential = header.word();
        if ((method == hello ? session != "-" : !opaque_id(session)) ||
            (method <= request_scopes ? credential != "-" : credential != "-" && !opaque_id(credential)))
            throw Error(ErrorCode::format, "Invalid session or credential field");
        if (method == request_access || method == request_scopes) {
            label = header.name();
            if (!valid_name(label) || label.size() > 64) throw Error(ErrorCode::invalid, "Invalid client label");
            if (method == request_scopes) scopes = parse_scopes(header.word());
        }
        if (method == history_invoke) {
            action = header.word();
            operation = std::ranges::find(history_operations, action, &HistoryOperation::name);
            if (operation == std::end(history_operations)) throw LiveError{"method", "Unknown history operation"};
            base = header.integer<Revision>();
            if (action != "context") token = header.word();
            std::istringstream schema(operation->fields);
            for (std::string field; schema >> field;) {
                if (field == "offset:offset") offset = header.integer<std::size_t>();
                else if (field == "limit:limit") count = header.integer<std::size_t>();
                else if (field == "name:string") name_arg = header.name();
                else if (field == "to:string") destination = header.name();
                else if (field == "checkpoint:digest") checkpoint = header.word();
                else if (field == "against:target") {
                    destination = header.word();
                    if (destination != "working" && !opaque_id(destination))
                        throw Error(ErrorCode::invalid, "Compare against a checkpoint or working");
                }
                else if (field == "theirs:digest") {
                    destination = header.word();
                    if (!opaque_id(destination)) throw Error(ErrorCode::invalid, "Invalid checkpoint");
                }
                else if (field == "take:keys") {
                    // "-" or comma-separated entity keys from a diff or combination plan.
                    const auto list = header.word();
                    for (std::size_t start = 0; list != "-" && start <= list.size();) {
                        const auto end = std::min(list.find(',', start), list.size());
                        auto key = list.substr(start, end - start);
                        if (key.empty() || key.size() > 256 || take.size() == combine_max_take ||
                            !std::ranges::all_of(key, [](char c) {
                                return std::isalnum(static_cast<unsigned char>(c)) || std::string_view(":/._-").find(c) != std::string_view::npos;
                            }))
                            throw Error(ErrorCode::invalid, "Expected - or comma-separated entity keys");
                        take.push_back(std::move(key));
                        start = end + 1;
                    }
                }
                else throw LiveError{"method", "Unsupported history field"};
            }
        }
        if (method == history_snapshot) {
            const auto query = header.word();
            const auto item = std::ranges::find(methods, query, &MethodInfo::name);
            method = static_cast<Method>(item - methods);
            if (method < tracks || method > automation_list || method == plugins_list)
                throw LiveError{"method", "Expected a project page"};
            checkpoint = header.word();
            if (!opaque_id(checkpoint)) throw Error(ErrorCode::invalid, "Invalid checkpoint");
        }
        if ((method >= tracks && method <= automation_list) || method == transport_meters) {
            base = header.integer<Revision>();
            if (method == clips || method == notes || method == source_notes || method == source_controls || method == ordinary_clips || method == connections_list ||
                method == lanes_list || method == variant_content || method == variant_sound_content || method == variant_sound_differences || method == script_text || method == script_results) parent = header.integer<std::uint64_t>();
            offset = header.integer<std::size_t>();
            count = header.integer<std::size_t>();
            if ((method == automation_list || method == inserts_list) && header.more() && !header.quoted())
                channel_filter = header.integer<std::uint64_t>();
            if (method == inserts_list && header.more()) device_filter = header.name();
        }
        if (method == device_describe) {
            base = header.integer<Revision>();
            name_arg = header.name();
            offset = header.integer<std::size_t>();
            count = header.integer<std::size_t>();
            if (header.more()) device_filter = header.name();
            if (name_arg.size() > max_version_name_bytes || device_filter.size() > max_version_name_bytes)
                throw Error(ErrorCode::limit, "Device description fields are too long");
        }
        if (method == device_query) {
            base = header.integer<Revision>();
            parent = header.integer<std::uint64_t>();
            slot = header.integer<std::uint64_t>();
            device_operation = header.name();
            device_arguments = header.name();
            if (device_operation.size() > 96 || device_arguments.size() > 160)
                throw Error(ErrorCode::limit, "Device query fields are too long");
        }
        if (method == device_values || method == device_match) {
            base = header.integer<Revision>();
            parent = header.integer<std::uint64_t>();
            slot = header.integer<std::uint64_t>();
            if (method == device_values) {
                offset = header.integer<std::size_t>();
                count = header.integer<std::size_t>();
                if (header.more()) device_filter = header.name();
            } else {
                name_arg = header.name();
                device_text = header.name();
            }
            if (std::max({name_arg.size(), device_text.size(), device_filter.size()}) > max_version_name_bytes)
                throw Error(ErrorCode::limit, "Device value fields are too long");
        }
        if (method == item_instrument) {
            base = header.integer<Revision>();
            item.region = {header.integer<std::uint64_t>()};
            item.type = header.name();
            auto word = next_word(header);
            if (!word.empty() && word != "slices") {
                Record first(word);
                item.offset = first.integer<std::uint64_t>();
                first.end();
                const auto end = header.integer<std::uint64_t>();
                if (end <= item.offset) throw Error(ErrorCode::invalid, "The selection must end after it starts");
                item.frames = end - item.offset;
                word = next_word(header);
            }
            item.slices = word == "slices";
            if (!word.empty() && !item.slices) throw Error(ErrorCode::format, "Expected slices");
        }
        if (method == notes_outside_key) {
            base = header.integer<Revision>();
            parent = header.integer<std::uint64_t>();
            name_arg = header.name();
            action = header.word();
            offset = header.integer<std::size_t>();
            count = header.integer<std::size_t>();
        }
        if (method == notes_key) {
            base = header.integer<Revision>();
            read_tick_range(header);
            if (header.more()) render_config.tracks = read_tracks(header, listening_table_max_rows);
        }
        if (method == presets_list) {
            base = header.integer<Revision>();
            offset = header.integer<std::size_t>();
            count = header.integer<std::size_t>();
            if (header.more()) device_filter = header.name();
        }
        if (method == preset_save) {
            base = header.integer<Revision>();
            parent = header.integer<std::uint64_t>();
            slot = header.integer<std::uint64_t>();
            name_arg = header.name();
        }
        if (method == preset_rename || method == preset_remove) {
            preset = header.word();
            if (method == preset_rename) name_arg = header.name();
        }
        if (method == preset_export) {
            preset = header.word();
            name_arg = header.name();
        }
        if (method == preset_import) {
            device_filter = header.name();
            import_files.push_back(read_import_file(header));
        }
        if (method == library_list) {
            offset = header.integer<std::size_t>();
            count = header.integer<std::size_t>();
            library.text = header.name();
            if (header.more()) library.source = header.name();
        }
        if (method == library_add) {
            base = header.integer<Revision>();
            asset = {header.integer<std::uint64_t>()};
            if (header.more()) name_arg = header.name();
        }
        if (method == library_set_tag || method == library_analyze) {
            sound = header.word();
            if (method == library_set_tag) tag = header.word();
            if (header.more()) name_arg = header.name();
        }
        if (method == changes) {
            base = header.integer<Revision>();
            offset = header.integer<std::size_t>();
            count = header.integer<std::size_t>();
        }
        if (method == timing_position) {
            base = header.integer<Revision>();
            position = {header.integer<std::int64_t>()};
            sample_rate = header.integer<unsigned>();
        }
        if (writing()) base = header.integer<Revision>();
        if ((method == commit || method == apply_document) && header.quoted()) {
            step = header.name();
            if (!valid_name(*step) || step->size() > max_step_name_bytes) throw Error(ErrorCode::invalid, "Invalid step name");
        }
        if ((method == preview || method == commit || method == apply_document) && header.more()) {
            if (header.word() != "short") throw Error(ErrorCode::format, "Expected short");
            brief = true;
        }
        if (method == script_run) {
            base = header.integer<Revision>();
            const auto mode = header.word();
            constexpr std::array modes{"check", "read", "preview", "commit"};
            const auto chosen = std::ranges::find(modes, mode) - modes.begin();
            if (chosen == std::ssize(modes)) throw Error(ErrorCode::invalid, "Invalid script mode");
            publish = chosen == 3;
            script.mode = static_cast<script::Mode>(std::min<std::ptrdiff_t>(chosen, 2));
            if (const auto seed = header.word(); seed != "-") {
                Record value(seed);
                script.seed = value.integer<std::int64_t>();
                value.end();
            }
            if (header.more()) {
                step = header.name();
                if (!valid_name(*step) || step->size() > max_step_name_bytes) throw Error(ErrorCode::invalid, "Invalid step name");
            }
            if (header.more()) {
                auto word = header.word();
                if (word == "save") {
                    script.save = header.name();
                    if (!valid_name(script.save)) throw Error(ErrorCode::invalid, "Invalid script name");
                    word = next_word(header);
                }
                if (word == "saved") {
                    script.saved = header.name();
                    if (!valid_name(script.saved)) throw Error(ErrorCode::invalid, "Invalid script name");
                } else if (!word.empty()) throw Error(ErrorCode::format, "Expected save or saved and the name of a script");
            }
        } else if (scripting()) {
            audio_id = header.word();
            if (!opaque_id(audio_id)) throw Error(ErrorCode::invalid, "Invalid script run ID");
        }
        if (method == assets_import) {
            base = header.integer<Revision>();
            import_files.push_back(read_import_file(header));
        }
        if (method == assets_import_files) base = header.integer<Revision>();
        if (method == assets_import_status || method == assets_import_cancel) {
            audio_id = header.word();
            if (!opaque_id(audio_id)) throw Error(ErrorCode::invalid, "Invalid audio import ID");
        }
        if (method >= project_save && method <= export_versions) base = header.integer<Revision>();
        if (method >= project_save_as && method <= export_versions) name_arg = header.name();
        if (method == files_status || method == files_cancel) {
            audio_id = header.word();
            if (!opaque_id(audio_id)) throw Error(ErrorCode::invalid, "Invalid save or export request ID");
        }
        if (method >= export_wav && method <= export_versions) {
            render_config.sample_rate = header.integer<unsigned>();
            render_config.production_stereo = true;
            read_tick_range(header);
            read_wave_options(header, method == export_tracks ? read_track_choices(header)
                                    : method == export_versions ? read_version_choices(header) : next_word(header));
        }
        if (method == transport_restart_effect || method == transport_restart_instrument) {
            parent = header.integer<std::uint64_t>();
            if (method == transport_restart_effect) slot = header.integer<std::uint64_t>();
            name_arg = header.name();
            instance_generation = header.integer<std::uint64_t>();
            if (!(method == transport_restart_effect ? slot : parent) || !instance_generation || !valid_device_id(name_arg))
                throw Error(ErrorCode::invalid, "Invalid device identity");
        }
        if (method == transport_seek) position = {header.integer<std::int64_t>()};
        if (method == transport_pattern_loop) {
            parent = header.integer<std::uint64_t>();
            if (header.more()) loop_tempo = header.integer<unsigned>();
            if (loop_tempo && *loop_tempo && (*loop_tempo < min_tempo || *loop_tempo > max_tempo))
                throw Error(ErrorCode::invalid, "The loop tempo must be 10000 to 999000 milli-BPM, or 0 to follow the song");
        }
        if (method == render_submit) {
            const auto source = header.word();
            const auto kind = source.starts_with("checkpoint-") ? source.substr(11) : source;
            if (kind != "revision" && kind != "candidate" && kind != "revision-stereo" && kind != "candidate-stereo" &&
                source != "run" && source != "run-stereo")
                throw Error(ErrorCode::invalid, "Invalid render source");
            candidate = kind == "candidate" || kind == "candidate-stereo";
            render_config.production_stereo = source.ends_with("-stereo");
            base = header.integer<Revision>();
            render_config.sample_rate = header.integer<unsigned>();
            read_tick_range(header);
            if (source.starts_with("checkpoint")) {
                checkpoint = header.word();
                if (!opaque_id(checkpoint)) throw Error(ErrorCode::invalid, "Invalid checkpoint");
            }
            if (source.starts_with("run")) {
                audio_id = header.word();
                if (!opaque_id(audio_id)) throw Error(ErrorCode::invalid, "Invalid script run ID");
            }
            if (header.more()) {
                if (header.word() != "tracks") throw Error(ErrorCode::format, "Expected tracks");
                render_config.tracks = read_tracks(header, listening_table_max_rows);
            }
        } else if (method == analysis_tracks) {
            base = header.integer<Revision>();
            render_config.sample_rate = header.integer<unsigned>();
            render_config.production_stereo = true;
            read_tick_range(header);
            table.bars = header.integer<unsigned>();
            if (table.bars > 1000) throw Error(ErrorCode::invalid, "Sections hold at most 1000 bars");
            table.analyzers = parse_listening_analyzers(header.word());
            if (auto option = next_word(header); option == "mixOnly") {
                table.mix_only = true;
                if (header.more()) throw Error(ErrorCode::invalid, "Measure the mix alone or chosen tracks, not both");
            } else if (!option.empty()) {
                table.tracks = read_tracks(option, listening_table_max_rows);
            }
            candidate = input.peek() != std::char_traits<char>::eof();
        } else if (method == analysis_asset) {
            base = header.integer<Revision>();
            asset = {header.integer<std::uint64_t>()};
            const auto range = header.word();
            if (range == "frames")
                analysis_config.range = FrameRange{header.integer<std::uint64_t>(), header.integer<std::uint64_t>()};
            else if (range != "full") throw Error(ErrorCode::invalid, "Invalid analysis range type");
            auto option_word = header.more() ? header.word() : std::string{};
            if (option_word == "summary") {
                std::size_t phrase_offset = 0;
                option_word = header.more() ? header.word() : std::string{};
                if (!option_word.empty() && option_word != "cuts") {
                    Record offset_record(option_word);
                    phrase_offset = offset_record.integer<std::size_t>();
                    offset_record.end();
                    option_word = header.more() ? header.word() : std::string{};
                }
                phrases = SamplePage{phrase_offset, sample_phrase_page};
            }
            if (option_word == "cuts") {
                cuts = SamplePage{header.more() ? header.integer<std::size_t>() : 0, sample_cut_page};
                option_word.clear();
            }
            if (!option_word.empty()) throw Error(ErrorCode::format, "Expected summary [phraseOffset] or cuts [cutOffset]");
        } else if (method == analysis_fit) {
            base = header.integer<Revision>();
            fit.region = {header.integer<std::uint64_t>()};
            fit.milli_bpm = header.integer<unsigned>();
            if (fit.milli_bpm && (fit.milli_bpm < min_tempo || fit.milli_bpm > max_tempo))
                throw Error(ErrorCode::invalid, "Tempo must lie between 10 and 999 BPM, or be 0 for the confirmed one");
            if (header.more()) fit.base = read_tracks(header, listening_table_max_rows);
        } else if (method == analysis_fit_candidates) {
            base = header.integer<Revision>();
            fit_candidates_req.start = {header.integer<std::int64_t>()};
            if (fit_candidates_req.start.value < 0 || fit_candidates_req.start.value >= max_tick)
                throw Error(ErrorCode::invalid, "Invalid start tick");
            fit_candidates_req.milli_bpm = header.integer<unsigned>();
            if (fit_candidates_req.milli_bpm && (fit_candidates_req.milli_bpm < min_tempo || fit_candidates_req.milli_bpm > max_tempo))
                throw Error(ErrorCode::invalid, "Tempo must lie between 10 and 999 BPM, or be 0 for the confirmed one");
            {
                std::istringstream assets_stream(header.word());
                for (std::string token_id; std::getline(assets_stream, token_id, ',');) {
                    Record asset_field(token_id);
                    const AudioAssetId candidate_asset{asset_field.integer<std::uint64_t>()};
                    asset_field.end();
                    if (fit_candidates_req.assets.size() == fit_max_candidates)
                        throw Error(ErrorCode::limit, "Compare at most " + std::to_string(fit_max_candidates) + " recordings at once");
                    fit_candidates_req.assets.push_back(candidate_asset);
                }
                if (fit_candidates_req.assets.empty()) throw Error(ErrorCode::format, "Expected asset IDs");
            }
            if (header.more()) fit_candidates_req.base = read_tracks(header, listening_table_max_rows);
        } else if (method == bounce_submit) {
            base = header.integer<Revision>();
            placement.channel = bounce.channel = header.integer<std::uint64_t>();
            placement.name = header.name();
            bounce.sample_rate = header.integer<unsigned>();
            read_tick_range(header);
            bounce.range = render_config.range;
            auto option = header.more() ? header.word() : std::string{};
            if (!option.empty() && option.front() >= '0' && option.front() <= '9') {
                Record list(option);
                for (const auto item : read_tracks(list, max_bounce_items)) bounce.items.push_back(item.value);
                option = header.more() ? header.word() : std::string{};
            }
            const auto flag = [&](std::string_view name) {
                if (option != name) return false;
                option = header.more() ? header.word() : std::string{};
                return true;
            };
            placement.before_effects = bounce.before_effects = flag("beforeEffects");
            bounce.tail = !flag("cutTail");
            placement.place = !flag("assetOnly");
            placement.mute_original = flag("muteOriginal");
            if (!option.empty() && option.front() >= '0' && option.front() <= '9') {
                placement.keep = VariantId{Record(option).integer<std::uint64_t>()};
                placement.time = static_cast<std::uint64_t>(juce::Time::currentTimeMillis() / 1000);
                option = header.more() ? header.word() : std::string{};
                if (placement.place || !bounce.tail || !bounce.items.empty() || bounce.range || section)
                    throw Error(ErrorCode::invalid, "The kept audio of a variant is the whole song: channel 0, full, with assetOnly and the tail");
            }
            if (!option.empty())
                throw Error(ErrorCode::format, "Expected item IDs, beforeEffects, cutTail, assetOnly, muteOriginal and keepVariant, in this order");
        } else if (method == bounce_status || method == bounce_cancel) {
            audio_id = header.word();
            if (!opaque_id(audio_id)) throw Error(ErrorCode::invalid, "Invalid audio job ID");
        } else if (method == analysis_phase) {
            base = header.integer<Revision>();
            phase_request.tracks = read_tracks(header, phase_max_tracks);
            phase_request.reference = {header.integer<std::uint64_t>()};
            phase_range_kind = header.word();
            if (phase_range_kind == "ticks") {
                phase_request.range = TickRange{Tick{header.integer<std::int64_t>()}, Tick{header.integer<std::int64_t>()}};
            } else if (phase_range_kind == "section") {
                phase_section = header.name();
            } else if (phase_range_kind != "full") {
                throw Error(ErrorCode::invalid, "Invalid phase range type");
            }
            if (header.more()) {
                const auto list = header.word();
                if (list != "-") {
                    std::istringstream tokens(list);
                    const auto parse_id = [](std::string_view text) {
                        std::uint64_t value{};
                        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
                        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !value)
                            throw Error(ErrorCode::invalid, "Invalid curve track ID");
                        return TrackId{value};
                    };
                    for (std::string token; std::getline(tokens, token, ',');) {
                        if (phase_request.curves.size() == phase_max_curves)
                            throw Error(ErrorCode::limit, "Ask for at most " + std::to_string(phase_max_curves) + " curves");
                        const auto colon = token.find(':');
                        if (colon == std::string::npos || colon == 0 || colon + 1 >= token.size())
                            throw Error(ErrorCode::invalid, "A curve is two track IDs joined by a colon");
                        phase_request.curves.emplace_back(parse_id(std::string_view(token).substr(0, colon)),
                                                          parse_id(std::string_view(token).substr(colon + 1)));
                    }
                }
            }
        } else if (method == analysis_submit || (method >= render_status && method <= render_release) ||
                   (method >= analysis_status && method <= analysis_release)) {
            audio_id = header.word();
            if (!opaque_id(audio_id)) throw Error(ErrorCode::invalid, "Invalid audio job ID");
            if (method == analysis_submit) {
                analysis_config.bins = header.integer<unsigned>();
                const auto range = header.word();
                if (range == "frames")
                    analysis_config.range = FrameRange{header.integer<std::uint64_t>(), header.integer<std::uint64_t>()};
                else if (range == "section") section = header.name();
                else if (range != "full") throw Error(ErrorCode::invalid, "Invalid analysis range type");
                if (header.more()) {
                    if (header.word() != "analyzers") throw Error(ErrorCode::format, "Expected analyzers");
                    listening.analyzers = parse_listening_analyzers(header.word());
                    while (header.more()) {
                        const auto option = header.word();
                        const bool chosen = !listening.compare_render_id.empty() || !stem_tracks.empty();
                        if (option == "bars" && !listening.bars && !chosen) {
                            listening.bars = true;
                        } else if (option == "events" && !listening.events && !chosen) {
                            listening.events = true;
                        } else if (option == "stems" && !chosen) {
                            stem_tracks = read_tracks(header, listening_max_stems);
                        } else if (option == "compare" && !chosen) {
                            listening.compare_render_id = header.word();
                            if (!opaque_id(listening.compare_render_id))
                                throw Error(ErrorCode::invalid, "Invalid audio job ID");
                        } else {
                            throw Error(ErrorCode::format, "Expected bars, events, compare or stems after analyzers");
                        }
                    }
                }
            }
        }
        header.end();
        if (method == preview || method == commit || ((method == render_submit || method == analysis_tracks) && candidate)) {
            const std::string batch(std::istreambuf_iterator<char>(input), {});
            if (batch_uses_names(batch)) {
                if (std::ranges::count(batch, '\n') > static_cast<std::ptrdiff_t>(batch_limit) + 1) refuse_batch_size();
                named_batch = batch;
            } else {
                std::istringstream records(batch);
                commands = read_batch(records);
                if (commands.empty() || commands.size() > batch_limit) refuse_batch_size();
            }
        } else if (method == script_run) {
            read_script(input);
        } else if (describes()) {
            if (!read_record(input, line) || line != "KJ-PLAN 1") throw Error(ErrorCode::format, "Unknown description signature");
            document.assign(std::istreambuf_iterator<char>(input), {});
        } else if (method == assets_import_files) {
            if (!read_record(input, line) || line != "KJ-IMPORT 1") throw Error(ErrorCode::format, "Unknown import signature");
            while (read_record(input, line)) {
                if (import_files.size() == batch_limit)
                    throw Error(ErrorCode::limit, "One import request holds at most 64 files");
                try {
                    Record record(line);
                    import_files.push_back(read_import_file(record));
                    record.end();
                } catch (const Error& error) {
                    throw Error(error.code, "file " + std::to_string(import_files.size()) + ": " + error.what());
                }
            }
            if (import_files.empty()) throw Error(ErrorCode::format, "An import request needs at least one file");
        } else if (input.peek() != std::char_traits<char>::eof()) {
            throw Error(ErrorCode::format, "Unexpected request body");
        }
    }
};

juce::String LiveSession::Pairing::scope_description() const {
    constexpr std::array labels{"Read musical material", "Edit musical material and use shared undo",
        "Observe playback position and state", "Control playback and restart failed devices with project read access",
        "Observe audio output status",
        "Render temporary audio in memory", "Read signal measurements of temporary audio",
        "Read historical music and variants", "Save durable checkpoints", "Create, rename and remove variant references",
        "Replace working music and reset undo, transport and connections",
        "Import local audio files", "Save the project to its own file or to a new one", "Export WAV files",
        "Save, rename and remove presets of your library, and import or export preset files",
        "See and use the sounds of every folder of your sample library, also folders you add later",
        "Add sounds to KJ's own sample folder and correct the tags of any sound. It can never remove or replace one"};
    static_assert(labels.size() == scope_names.size());
    juce::StringArray requested_labels;
    for (std::size_t i = 0; i < labels.size(); ++i)
        if (scopes & (1u << i)) requested_labels.add(labels[i]);
    return requested_labels.joinIntoString("\n");
}

struct LiveSession::Exchange {
    Request request;
    std::promise<var> result;
};

struct LiveSession::PendingImport {
    ImportRequest info;
    std::string owner;
    Revision base{};
    std::vector<StagedAudioImport> staged;
    bool batch{}; // Reports a list of assets and names the file that failed.
    bool approved{};
    std::size_t next{}; // The file to decode. A bad file does not stop the check of the others.
    std::vector<ImportedAudio> contents; // Empty once a file was refused.
    std::vector<ImportProblem> problems;
};

namespace {
struct FileWords { const char *denied_code, *denied, *timeout, *cancelled; };
FileWords file_words(LiveSession::FileRequest::Kind kind) {
    using Kind = LiveSession::FileRequest::Kind;
    if (kind == Kind::save)
        return {"save_denied", "The save was denied by the musician", "Save confirmation timed out", "The save was cancelled"};
    if (kind == Kind::preset_import)
        return {"import_denied", "The import was denied by the musician", "Import confirmation timed out", "The import was cancelled"};
    return {"export_denied", "The export was denied by the musician", "Export confirmation timed out", "The export was cancelled"};
}
} // namespace

struct LiveSession::PendingFile {
    FileRequest info;
    std::string owner;
    Revision base{};
    std::shared_ptr<const Project> project; // An export writes the revision the client observed.
    RenderConfig config;
    TrackExportOptions options;
    std::vector<VariantId> versions;
    juce::var external{};
    std::string preset; // The library preset to export.
    const InstrumentProvider* provider{}; // Of a preset file. Registrations live as long as the catalog.
    std::shared_ptr<LocalMediaFile> file; // Pinned until the import ends.
    std::string name; // Of the imported preset.
    bool approved{}; // The client may act without a confirmation.
};

std::uint64_t LiveSession::ImportRequest::bytes() const {
    std::uint64_t total{};
    for (const auto& file : files) total += file.bytes;
    return total;
}

LiveSession::LiveSession(WorkspaceState& workspace, Transport& controller)
    : state(workspace), transport(controller), audio(workspace.devices),
      scripts(program_beside("kj-script"), workspace.devices, application_media_services()) {}

LiveSession::~LiveSession() = default;

void LiveSession::start() {
    if (pipe) return;
    session_id = platform::LocalPipe::random_id();
    if (generation != state.generation) home.clear();
    generation = state.generation;
    pipe = std::make_unique<platform::LocalPipe>([this](auto bytes, auto pid, const auto& cancelled) {
        return receive(std::move(bytes), pid, cancelled);
    });
}

void LiveSession::stop() {
    pipe.reset();
    for (const auto& grant : grants) transport.revoke_intent(grant.client.ticket);
    audio.clear();
    grants.clear();
    pairing.reset();
    drop_requests();
    lost.clear();
}

void LiveSession::remember_loss(const std::string& ticket, const char* reason) {
    lost.push_back({ticket, reason});
    if (lost.size() > 16) lost.pop_front();
}

void LiveSession::record_outcome(std::deque<RequestOutcome>& outcomes, RequestOutcome outcome) {
    outcomes.push_back(std::move(outcome));
    if (outcomes.size() > 16) outcomes.pop_front();
}

void LiveSession::cancel_export() {
    // The workspace owns the export and cleans up. A publication that already started still completes.
    if (running_export) running_export->task->control.cancel();
    running_export.reset();
}

void LiveSession::refuse_export(const std::string& owner) const {
    const auto refuse = [](const char* what, const char* key, const std::string& id, std::uint64_t done, std::uint64_t total) {
        const auto percent = total ? " (" + std::to_string(100 * std::min(done, total) / total) + "% done)" : std::string();
        throw LiveError{"busy", std::string("Your ") + what + " " + id + " is still running" + percent + ". Follow or cancel it, then ask again",
                        nullptr, object({{key, juce::String(id)}, {"state", "running"}, {"completedFrames", number(done)},
                                         {"totalFrames", number(total)}, {"retryAfterSeconds", 2}})};
    };
    if (running_export && same_ticket(running_export->owner, owner)) {
        const auto& task = *running_export->task;
        if (task.state == WaveExportTask::State::running)
            refuse("export", "requestId", running_export->id, task.completed.load(std::memory_order_relaxed), task.total.load(std::memory_order_relaxed));
    }
    for (const auto& job : bounces)
        if (same_ticket(job.owner, owner) && job.task->state == AudioRenderTask::State::running)
            refuse("render to audio", "jobId", job.id, job.task->completed.load(std::memory_order_relaxed), job.task->total.load(std::memory_order_relaxed));
    // The musician or another client started it, so its ID stays private.
    throw LiveError{"busy", "Another render or export is running. Ask again when it has ended", nullptr, object({{"retryAfterSeconds", 5}})};
}

void LiveSession::drop_requests_for(const std::string& owner) {
    if (import_request && same_ticket(import_request->owner, owner)) import_request.reset();
    if (file_request && same_ticket(file_request->owner, owner)) file_request.reset();
    if (running_export && same_ticket(running_export->owner, owner)) cancel_export();
    if (running_preset && same_ticket(running_preset->owner, owner)) running_preset.reset();
    // The workspace owns the render. A finished one ignores the stop.
    scripts.drop(owner);
    std::erase_if(bounces, [&](const Bounce& job) { return same_ticket(job.owner, owner) && (job.task->stop.request_stop(), true); });
    std::erase_if(phase_jobs, [&](const PhaseJob& job) { return !job.owner.empty() && same_ticket(job.owner, owner); });
    for (auto* outcomes : {&import_outcomes, &file_outcomes})
        std::erase_if(*outcomes, [&](const RequestOutcome& item) { return same_ticket(item.owner, owner); });
}

void LiveSession::drop_requests() {
    scripts.clear();
    import_request.reset();
    import_outcomes.clear();
    file_request.reset();
    cancel_export();
    running_preset.reset(); // Its worker ends without an effect.
    file_outcomes.clear();
    for (const auto& job : bounces) job.task->stop.request_stop();
    bounces.clear();
}

var LiveSession::describe_editors(std::span<const EditorRecord> editors) const {
    juce::Array<var> result;
    for (const auto& editor : editors) {
        const auto place = state.editor_place(editor);
        result.add(object({{"channelId", number(editor.channel)}, {"channelName", utf8(place.channel)}, {"slotId", number(editor.slot)},
            {"position", static_cast<int>(place.position)}, {"type", juce::String(editor.type)}, {"name", utf8(place.device)},
            {"state", editor.status()}}));
    }
    return result;
}

// #245: the musician sees which window keeps this client from going on.
void LiveSession::wait_for_editors(const std::string& owner, const EditorConflict& refused) {
    const auto grant = std::ranges::find_if(grants, [&](const Grant& each) { return same_ticket(each.client.ticket, owner); });
    if (grant == grants.end()) return;
    editor_wait = WaitingEditors{{grant->client.label, refused.editors}, owner, state.editor_pending(), grant_now() + approval_window};
}

std::optional<LiveSession::EditorWait> LiveSession::waiting_editors() const {
    if (!editor_wait || state.generation != generation || grant_now() >= editor_wait->until) return {};
    if (std::ranges::none_of(grants, [&](const Grant& grant) { return same_ticket(grant.client.ticket, editor_wait->owner); })) return {};
    auto wait = editor_wait->wait;
    const auto open = state.editors();
    std::erase_if(wait.editors, [&](EditorRecord& waited) {
        const auto now = std::ranges::find_if(open, [&](const EditorRecord& editor) {
            return editor.channel == waited.channel && editor.slot == waited.slot && editor.type == waited.type;
        });
        if (now == open.end() || now->phase == EditorPhase::failed) return true;
        waited.phase = now->phase;
        return editor_wait->changed && !now->pending && now->phase == EditorPhase::open;
    });
    if (wait.editors.empty()) return {};
    return wait;
}

var LiveSession::refusal(const Request& r, const Error& error) {
    auto result = failure(r.id, error, r.commands);
    if (const auto* editors = dynamic_cast<const EditorConflict*>(&error)) {
        wait_for_editors(r.credential, *editors);
        auto& out = *result["error"].getDynamicObject();
        if (!out.hasProperty("details")) out.setProperty("details", object({}));
        result["error"]["details"].getDynamicObject()->setProperty("editors", describe_editors(editors->editors));
        return result;
    }
    // The base of project.changes is the question itself.
    if (error.code != ErrorCode::conflict || r.method == changes || r.base == state.view.revision ||
        std::ranges::none_of(method_fields(r.method), [](const var& field) { return field["type"] == "revision"; }))
        return result;
    constexpr DiffPage first{0, 16, 8};
    result["error"].getDynamicObject()->setProperty("details", object({{"changes", revision_changes(state, r.base, first)}}));
    return result;
}

void LiveSession::revoke() {
    for (const auto& grant : grants) {
        transport.revoke_intent(grant.client.ticket);
        audio.discard(grant.client.ticket);
        remember_loss(grant.client.ticket, "revoked");
    }
    if (pairing) remember_loss(pairing->ticket, "revoked");
    // Revoking clients cancels their jobs only: the musician's panel job keeps running and publishes its result.
    std::erase_if(phase_jobs, [this](const PhaseJob& job) {
        if (job.owner.empty()) return false;
        try {
            audio.cancel(job.owner, job.id, AudioJobKind::analysis);
            audio.release(job.owner, job.id, AudioJobKind::analysis);
        } catch (const Error&) {
        }
        return true;
    });
    grants.clear();
    pairing.reset();
    drop_requests();
}

void LiveSession::synchronize() {
    if (generation != state.generation) {
        for (const auto& grant : grants) transport.revoke_intent(grant.client.ticket);
        audio.clear();
        grants.clear();
        pairing.reset();
        phase_jobs.clear();
        drop_requests();
        lost.clear();
        home.clear();
        session_id = platform::LocalPipe::random_id();
        generation = state.generation;
    }
    const auto now = grant_now();
    if (pairing && now >= pairing_deadline) {
        remember_loss(pairing->ticket, "expired");
        pairing.reset();
    }
    if (import_request && !import_request->approved && now >= import_deadline) {
        record_outcome(import_outcomes, {import_request->info.id, import_request->owner, "timeout", "timeout",
            "Audio import confirmation timed out", {}});
        import_request.reset();
    }
    if (file_request && now >= file_deadline) {
        record_outcome(file_outcomes, {file_request->info.id, file_request->owner, "timeout", "timeout",
            file_words(file_request->info.kind).timeout, {}});
        file_request.reset();
    }
    std::erase_if(grants, [this, now](const Grant& grant) {
        const bool watched = grant.allow_all && grant.client.process;
        if (watched ? grant.client.process->running() : grant.expires > now) return false;
        transport.revoke_intent(grant.client.ticket);
        audio.discard(grant.client.ticket);
        drop_requests_for(grant.client.ticket);
        remember_loss(grant.client.ticket, "expired");
        return true;
    });
    audio.sweep();
}

std::optional<LiveSession::Pairing> LiveSession::pending() const {
    if (state.generation != generation || grant_now() >= pairing_deadline) return {};
    return pairing;
}

std::optional<LiveSession::ImportRequest> LiveSession::pending_import() const {
    if (state.generation != generation || !import_request || import_request->approved ||
        grant_now() >= import_deadline) return {};
    return import_request->info;
}

std::optional<LiveSession::FileRequest> LiveSession::pending_file() const {
    if (state.generation != generation || !file_request || file_request->approved || grant_now() >= file_deadline) return {};
    return file_request->info;
}

LiveSession::Clock::time_point LiveSession::grant_now() const {
#ifdef KJ_ENABLE_LIVE_VERIFICATION
    return Clock::now() + grant_clock_offset;
#else
    return Clock::now();
#endif
}

void LiveSession::decide(const std::string& ticket, bool allow, bool write) {
    synchronize();
    if (!pairing || pairing->ticket != ticket) throw Error(ErrorCode::missing, "The connection request expired");
    auto client = std::move(*pairing);
    pairing.reset();
    const auto scopes = client.scopes ? client.scopes : (project_read | (write ? project_write : 0u));
    if (allow) grants.push_back({std::move(client), grant_now() + 30min, scopes, 0, {}, {}, 0, {}, {}, 0, {}, {}, ++grant_serial});
    else remember_loss(client.ticket, "denied");
}

void LiveSession::allow_all(const std::string& request) {
    synchronize();
    if (pairing && pairing->ticket == request) {
        pairing->scopes = every_scope;
        decide(request, true, true);
        grants.back().allow_all = true;
        return;
    }
    const bool importing = import_request && !import_request->approved && import_request->info.id == request;
    const bool filing = file_request && file_request->info.id == request;
    if (!importing && !filing) throw Error(ErrorCode::missing, "The request expired");
    const auto& owner = importing ? import_request->owner : file_request->owner;
    for (auto& grant : grants)
        if (same_ticket(grant.client.ticket, owner)) grant.allow_all = true;
    if (importing) decide_import(request, true);
    else decide_file(request, true);
}

void LiveSession::decide_import(const std::string& id, bool allow) {
    synchronize();
    if (!import_request || import_request->approved || import_request->info.id != id)
        throw Error(ErrorCode::missing, "The audio import request expired");
    if (!allow) {
        const auto request = std::move(import_request);
        record_outcome(import_outcomes, {request->info.id, request->owner, "denied", "import_denied",
            "Audio import was denied by the musician", {}});
        return;
    }
    import_request->approved = true;
    advance_import();
}

namespace {
std::string path_text(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

// A project's name as a folder that every platform can store.
std::string project_folder_name(const std::string& project) {
    try { return output_file_name(file_name_part(project, max_output_name_bytes), ""); }
    catch (const Error&) { return "New Project"; }
}

var file_receipt(const char* state, const std::string& id, const std::filesystem::path& path, Revision revision) {
    return object({{"state", state}, {"requestId", id.empty() ? var{} : var(juce::String(id))},
        {"fileName", utf8(path_text(path.filename()))}, {"path", utf8(path_text(path))}, {"revision", number(revision)}});
}

var decibels(const std::optional<double>& value) { return value ? var(std::round(*value * 100) / 100) : var{}; }
var peak_decibels(double peak) { return decibels(peak > 0 ? std::optional{20 * std::log10(peak)} : std::nullopt); }

var describe_format(const WaveExportOptions& wave, unsigned sample_rate) {
    auto format = object({{"fileFormat", std::string(audio_file_format_name(wave.format)).c_str()},
        {"sampleRateHz", int(sample_rate)}, {"channels", 2},
        {"samples", std::string(wave_samples_name(wave.samples)).c_str()}, {"dither", wave.dither}});
    if (wave.format == AudioFileFormat::ogg)
        format.getDynamicObject()->setProperty("quality", wave.quality.value_or(vorbis_quality_default));
    if (wave.format == AudioFileFormat::mp3)
        format.getDynamicObject()->setProperty("bitrateKbps", int(wave.bitrate_kbps.value_or(mp3_bitrate_default_kbps)));
    return format;
}

// The files of a track export, and what they are to the mix.
void describe_tracks(juce::DynamicObject& out, const TrackExportResult& result) {
    const auto& wave = result.options.wave;
    out.setProperty("format", describe_format(wave, result.sample_rate));
    out.setProperty("frameCount", number(result.frames));
    out.setProperty("durationSeconds", static_cast<double>(result.frames) / result.sample_rate);
    out.setProperty("trimmedFrames", number(result.trimmed_frames));
    out.setProperty("effectTailTruncated", result.effect_tail_truncated);
    out.setProperty("measurementsStage", std::string(result.measurements_stage).c_str());
    out.setProperty("clippedSamples", number(result.clipped_samples()));
    out.setProperty("addsUpToMix", result.plan.adds_up_to_mix);
    juce::Array<var> files, skipped;
    const auto kind = [](bool group) { return group ? "group" : "track"; };
    for (const auto& file : result.plan.files)
        files.add(object({{"fileName", utf8(file.file_name)}, {"channelId", number(file.channel)}, {"kind", kind(file.group)},
            {"effects", file.before ? "before" : "after"}, {"peakDbfs", peak_decibels(file.peak)},
            {"clippedSamples", number(wave.format == AudioFileFormat::ogg || wave.format == AudioFileFormat::mp3 ||
                                      wave.samples == WaveSamples::float32 ? 0 : file.over_range)}}));
    for (const auto& skip : result.plan.skipped)
        skipped.add(object({{"channelId", number(skip.channel)}, {"kind", kind(skip.group)}, {"reason", std::string(skip.reason).c_str()}}));
    out.setProperty("files", files);
    out.setProperty("skipped", skipped);
}

// One whole mix for each version, measured like a single export.
void describe_versions(juce::DynamicObject& out, const VersionExportResult& result) {
    out.setProperty("format", describe_format(result.options, result.sample_rate));
    out.setProperty("measurementsStage", "pre-encode");
    out.setProperty("clippedSamples", number(result.clipped_samples()));
    juce::Array<var> files;
    for (const auto& file : result.files)
        files.add(object({{"fileName", utf8(file.file_name)}, {"variantId", number(file.id)}, {"name", utf8(file.name)},
            {"frameCount", number(file.result.frames)},
            {"durationSeconds", static_cast<double>(file.result.frames) / result.sample_rate},
            {"trimmedFrames", number(file.result.trimmed_frames)}, {"effectTailTruncated", file.result.effect_tail_truncated},
            {"peakDbfs", peak_decibels(std::max(file.result.left_peak, file.result.right_peak))},
            {"truePeakDbtp", decibels(file.result.true_peak_dbtp)}, {"integratedLufs", decibels(file.result.loudness_lufs)},
            {"clippedSamples", number(file.result.clipped_samples())}}));
    out.setProperty("files", files);
}
} // namespace

void LiveSession::apply_editors(const std::string& id) {
    synchronize();
    if (!file_request || file_request->info.id != id) throw Error(ErrorCode::missing, "The save or export request expired");
    auto& request = *file_request;
    if (request.info.editors.empty()) return;
    // Otherwise the file would also hold edits that the client never saw.
    if (state.view.revision != request.base)
        throw Error(ErrorCode::conflict, "The project changed after this request. Export without the plug-in changes, or let the agent ask again");
    if (!state.apply_editors()) throw Error(ErrorCode::conflict, "KJ could not read every plug-in window. Finish the gesture and try again, or export without the changes");
    request.info.editors.clear();
    request.project = state.view.project;
    request.base = state.view.revision;
}

void LiveSession::decide_file(const std::string& id, bool allow, const std::filesystem::path& chosen, bool replace) {
    synchronize();
    if (!file_request || file_request->info.id != id) throw Error(ErrorCode::missing, "The save or export request expired");
    const auto request = std::move(file_request);
    const auto kind = request->info.kind;
    const auto fail = [&](const char* status, std::string code, std::string message) {
        record_outcome(file_outcomes, {id, request->owner, status, std::move(code), std::move(message), {}});
    };
    if (!allow) {
        fail("denied", file_words(kind).denied_code, file_words(kind).denied);
        return;
    }
    // Created only once the musician agreed, and taken back when nothing could start.
    struct Folder {
        std::filesystem::path path;
        ~Folder() {
            std::error_code ignored;
            if (!path.empty()) std::filesystem::remove(path, ignored); // Refuses a folder with files.
        }
    } created;
    try {
        const auto& path = chosen.empty() ? request->info.path : chosen;
        if (chosen.empty() && request->info.new_folder) {
            create_new_folder(path.parent_path());
            created.path = path.parent_path();
        }
        const auto started = [&] {
            created.path.clear();
            // A folder that the musician chose for an export serves the next files too, unless it is another project's.
            if (request->info.new_folder && (chosen.empty() ||
                (kind != FileRequest::Kind::preset_export && !holds_project(path.parent_path())))) home = path.parent_path();
        };
        const bool overwrite = !chosen.empty() && replace;
        if (kind == FileRequest::Kind::preset_export || kind == FileRequest::Kind::preset_import) {
            run_preset(*request, path, overwrite);
            started();
            return;
        }
        if (kind != FileRequest::Kind::save) {
            std::shared_ptr<WaveExportTask> task;
            if (kind == FileRequest::Kind::tracks) {
                task = file_actions.export_tracks(AtomicFolder::target(path), request->project, request->config, request->options);
            } else if (kind == FileRequest::Kind::versions) {
                task = file_actions.export_versions(AtomicFolder::target(path), request->project, request->config, request->versions,
                                                    request->options.wave);
            } else {
                auto destination = select_wave_destination(path, state.path);
                if (destination.exists() && !overwrite)
                    throw Error(ErrorCode::conflict, "A file with this name already exists");
                task = file_actions.export_wave(std::move(destination), request->project, request->config, overwrite,
                                                request->options.wave);
            }
            if (!task) throw LiveError{"busy", "Another export is running"};
            running_export = RunningExport{id, request->owner, request->base, std::move(task), request->external,
                request->info.editors.empty() ? var{} : describe_editors(request->info.editors)};
            started();
            return;
        }
        if (state.view.revision != request->base)
            throw Error(ErrorCode::conflict, "Working revision changed during save confirmation");
        state.require_synchronized();
        file_actions.save(path, !overwrite);
        started();
        record_outcome(file_outcomes, {id, request->owner, "completed", {}, {}, file_receipt("completed", id, state.path, request->base)});
    } catch (const LiveError& error) {
        fail("failed", error.code, error.message);
        throw std::runtime_error(error.message);
    } catch (const Error& error) {
        fail("failed", std::string(code_name(error.code)), error.what());
        throw;
    } catch (const std::exception& error) {
        fail("failed", "internal", error.what());
        throw;
    }
}

// ADR-080: the plug-in answers on a worker thread. Only then does the library or the destination change, and only if the
// request still stands.
void LiveSession::run_preset(PendingFile& request, const std::filesystem::path& path, bool replace) {
    if (state.preset_work.busy()) throw LiveError{"busy", "Another preset file is being read or written"};
    struct Result { DeviceState state; std::vector<std::uint8_t> bytes; };
    const auto result = std::make_shared<Result>();
    const auto* provider = request.provider;
    const bool importing = request.info.kind == FileRequest::Kind::preset_import;
    std::function<void()> work;
    if (importing) work = [result, provider, file = request.file] { result->state = read_preset_file(*provider, *file); };
    else work = [result, provider, preset = state.presets.find(request.preset)] { result->bytes = encode_preset_file(*provider, preset); };
    state.preset_work.start(std::move(work), [this, result, provider, importing, path, replace, id = request.info.id,
                                              preset = request.preset, name = request.name](std::exception_ptr error) {
        if (!running_preset || running_preset->id != id) return;
        const auto owner = std::exchange(running_preset, {})->owner;
        const auto fail = [&](std::string code, std::string message) {
            record_outcome(file_outcomes, {id, owner, "failed", std::move(code), std::move(message), {}});
        };
        try {
            if (error) std::rethrow_exception(error);
            PresetInfo info;
            if (importing) {
                const bool effect = state.devices.processor_effect(provider->id) == provider;
                info = state.presets.save(name, effect, result->state, provider->fingerprint);
            } else {
                info = state.presets.info(preset);
                write_preset_file(path, result->bytes, replace);
            }
            std::ostringstream data;
            write_preset(data, info, state.devices, false);
            auto receipt = file_receipt("completed", id, path, state.view.revision);
            receipt.getDynamicObject()->setProperty("preset", juce::JSON::parse(juce::String::fromUTF8(data.str().c_str())));
            record_outcome(file_outcomes, {id, owner, "completed", {}, {}, std::move(receipt)});
        } catch (const Error& failure) {
            fail(std::string(code_name(failure.code)), failure.what());
        } catch (const std::exception& failure) {
            fail("internal", failure.what());
        }
    });
    running_preset = RunningPreset{request.info.id, request.owner, path};
}

void LiveSession::advance_file() {
    if (!file_request || !file_request->approved) return;
    const auto id = file_request->info.id;
    // The outcome is already recorded for the client.
    try { decide_file(id, true); } catch (const std::exception&) {}
}

void LiveSession::advance_export() {
    if (!running_export || running_export->task->state == WaveExportTask::State::running) return;
    const auto finished = std::move(*running_export);
    running_export.reset();
    const auto& task = *finished.task;
    if (task.state == WaveExportTask::State::cancelled) {
        record_outcome(file_outcomes, {finished.id, finished.owner, "cancelled", "cancelled", "The export was cancelled", {}});
        return;
    }
    if (task.state == WaveExportTask::State::failed) {
        record_outcome(file_outcomes, {finished.id, finished.owner, "failed", task.error_code, task.error, {}});
        return;
    }
    auto result = file_receipt("completed", finished.id, task.path, finished.base);
    auto& out = *result.getDynamicObject();
    if (!finished.external.isVoid()) out.setProperty("externalMidiWarnings", finished.external);
    if (!finished.left_out.isVoid()) out.setProperty("pendingEditors", finished.left_out);
    if (task.tracks || task.versions) {
        if (task.tracks) describe_tracks(out, *task.tracks);
        else describe_versions(out, *task.versions);
        record_outcome(file_outcomes, {finished.id, finished.owner, "completed", {}, {}, std::move(result)});
        return;
    }
    const auto& wave = task.result.options;
    auto fmt = object({{"fileFormat", std::string(audio_file_format_name(wave.format)).c_str()},
        {"sampleRateHz", int(task.result.sample_rate)}, {"channels", int(task.result.channels)},
        {"samples", std::string(wave_samples_name(wave.samples)).c_str()}, {"dither", wave.dither}});
    if (wave.format == AudioFileFormat::ogg)
        fmt.getDynamicObject()->setProperty("quality", wave.quality.value_or(vorbis_quality_default));
    if (wave.format == AudioFileFormat::mp3)
        fmt.getDynamicObject()->setProperty("bitrateKbps", int(wave.bitrate_kbps.value_or(mp3_bitrate_default_kbps)));
    out.setProperty("format", fmt);
    out.setProperty("frameCount", number(task.result.frames));
    out.setProperty("durationSeconds", static_cast<double>(task.result.frames) / task.result.sample_rate);
    out.setProperty("wholeRenderPreClampOverRangeSamples", number(task.result.left_over_range + task.result.right_over_range));
    out.setProperty("effectTailFrames", number(task.result.effect_tail_frames));
    out.setProperty("effectTailTruncated", task.result.effect_tail_truncated);
    out.setProperty("measurementsStage", std::string(task.result.measurements_stage).c_str());
    const auto peak = std::max(task.result.left_peak, task.result.right_peak);
    out.setProperty("trimmedFrames", number(task.result.trimmed_frames));
    out.setProperty("peakDbfs", peak_decibels(peak));
    out.setProperty("truePeakDbtp", decibels(task.result.true_peak_dbtp));
    out.setProperty("integratedLufs", decibels(task.result.loudness_lufs));
    out.setProperty("clippedSamples", number(task.result.clipped_samples()));
    record_outcome(file_outcomes, {finished.id, finished.owner, "completed", {}, {}, std::move(result)});
}

void LiveSession::advance_import() {
    if (!import_request || !import_request->approved) return;
    const auto fail = [this](const std::string& code, const std::string& message, var details = {}) {
        const auto request = std::move(import_request);
        record_outcome(import_outcomes, {request->info.id, request->owner, "failed", code, message, {}, std::move(details)});
    };
    if (state.view.revision != import_request->base) {
        fail("conflict", "Working revision changed during import confirmation");
        return;
    }
    const auto index = import_request->next++;
    const auto& file = import_request->info.files[index];
    const auto refuse = [&](const char* code, const char* message) {
        import_request->problems.push_back({index, file.path, code, message});
        import_request->contents.clear(); // Nothing will be imported, so do not hold the audio.
    };
    try {
        auto content = import_request->staged[index].admit(audio_import::convert);
        if (import_request->problems.empty()) import_request->contents.push_back(std::move(content));
    } catch (const Error& error) {
        refuse(code_name(error.code).data(), error.what());
    } catch (const std::exception& error) {
        refuse("internal", error.what());
    }
    import_request->staged[index].release();
    if (import_request->next < import_request->info.files.size()) return;
    if (const auto& problems = import_request->problems; !problems.empty()) {
        if (import_request->batch) {
            const auto refused = refuse_files(problems, import_request->info.files.size());
            fail(refused.code, refused.message, refused.details);
        } else {
            fail(problems.front().code, std::string(problems.front().message));
        }
        return;
    }

    const auto request = std::move(import_request);
    const auto& files = request->info.files;
    try {
        std::vector<Command> commands;
        for (std::size_t i = 0; i < files.size(); ++i)
            commands.push_back(AdmitAudioAsset{files[i].name, request->contents[i].content});
        const auto edited = state.commit_result(commands, request->base, files.size());
        const auto describe = [&](std::size_t i) {
            const auto& [content, delay] = request->contents[i];
            const auto& media = content->metadata();
            auto asset = object({{"assetId", number(edited.created_assets[i].value)}, {"name", utf8(files[i].name)},
                {"sampleRateHz", int(media.rate)}, {"channels", int(media.channels)},
                {"frames", static_cast<juce::int64>(media.frames)}, {"digest", juce::String(media.digest)},
                {"bytes", static_cast<juce::int64>(media.bytes)}, {"mediaType", juce::String(media.media_type)}});
            if (delay) asset.getDynamicObject()->setProperty("encoderDelay", object({{"known", delay->known},
                {"removedStartFrames", number(delay->removed_start)}, {"removedEndFrames", number(delay->removed_end)}}));
            return asset;
        };
        auto result = request->batch ? object({}) : describe(0);
        auto& out = *result.getDynamicObject();
        if (request->batch) {
            juce::Array<var> assets;
            for (std::size_t i = 0; i < files.size(); ++i) assets.add(describe(i));
            out.setProperty("assets", assets);
        }
        out.setProperty("state", "completed");
        out.setProperty("revision", number(edited.state.revision));
        out.setProperty("changed", true);
        out.setProperty("createdAssets", serialize_ids(edited.created_assets));
        record_outcome(import_outcomes, {request->info.id, request->owner, "completed", {}, {}, std::move(result)});
    } catch (const Error& error) {
        record_outcome(import_outcomes, {request->info.id, request->owner, "failed", std::string(code_name(error.code)),
            error.what(), {}});
    } catch (const std::exception& error) {
        record_outcome(import_outcomes, {request->info.id, request->owner, "failed", "internal", error.what(), {}});
    }
}

juce::String LiveSession::status() const {
    if (!pipe) return {};
    if (pending()) return "Local access: connection request awaiting review";
    if (pending_import()) return "Local access: audio import awaiting confirmation";
    if (const auto request = pending_file()) {
        const auto kind = request->kind;
        return juce::String("Local access: ") + (kind == FileRequest::Kind::save ? "save" :
            kind == FileRequest::Kind::preset_import ? "preset import" : "export") + " awaiting confirmation";
    }
    if (running_preset) return "Local access: waiting for a plug-in to read or write a preset file";
    if (import_request && import_request->approved)
        return "Local access: importing audio " + juce::String(import_request->next) + " of " +
            juce::String(import_request->info.files.size());
    // A run that is over in a moment does not flicker in the footer.
    if (const auto run = scripts.active(); run && run->elapsed > script_shown_after)
        return "Script \"" + utf8(run->step).toString() + "\"" +
            (run->progress > 0 ? " " + juce::String(static_cast<int>(run->progress * 100)) + "%" : juce::String()) +
            (run->progress_text.empty() ? juce::String() : ": " + utf8(run->progress_text).toString());
    if (grants.empty()) return "Local access: waiting for a client";
    return "Local access: " + juce::String(grants.size()) +
        (grants.size() == 1 ? " authorized client" : " authorized clients") +
        (std::ranges::any_of(grants, &Grant::allow_all) ? ", Allow All is on" : "");
}

std::vector<LiveSession::Connection> LiveSession::connections() const {
    std::vector<Connection> clients;
    for (const auto& grant : grants) {
        auto client = grant.client;
        client.scopes = grant.scopes;
        clients.push_back({juce::String(client.label) + (grant.allow_all ? " - Allow All" : ""),
                           client.scope_description().replace("\n", ", ")});
    }
    return clients;
}

std::string LiveSession::receive(std::string bytes, std::uint32_t pid, const platform::LocalPipe::Cancelled& cancelled) {
    auto job = std::make_shared<Exchange>();
    auto& request = job->request;
    request.raw = std::move(bytes);
    request.pid = pid;
    var reply;
    try {
        request.parse();
        if (cancelled()) return {};
        auto future = job->result.get_future();
        {
            std::scoped_lock lock(mailbox_lock);
            mailbox = job;
        }
        const auto deadline = Clock::now() + 5s;
        while (future.wait_for(20ms) != std::future_status::ready) {
            const auto gone = cancelled();
            if (gone || Clock::now() >= deadline) {
                std::scoped_lock lock(mailbox_lock);
                if (mailbox == job) mailbox.reset();
                if (gone) return {};
                throw LiveError{"timeout", "Response deadline exceeded"};
            }
        }
        reply = future.get();
    } catch (const Error& error) {
        reply = failure(request.id, error);
    } catch (const LiveError& error) {
        reply = failure(request.id, error.code, error.message.c_str(), error.reason, error.details);
    } catch (const std::exception&) {
        reply = failure(request.id, "internal", "Could not process the live request");
    }
    return juce::JSON::toString(reply, true).toStdString();
}

void LiveSession::service_phase() {
    for (auto it = phase_jobs.begin(); it != phase_jobs.end();) {
        if (it->generation != state.generation) {
            try {
                audio.cancel(it->owner, it->id, AudioJobKind::analysis);
                audio.release(it->owner, it->id, AudioJobKind::analysis);
            } catch (const Error&) {
            }
            it = phase_jobs.erase(it);
            continue;
        }
        try {
            const auto info = audio.status(it->owner, it->id, AudioJobKind::analysis);
            if (info.state == AudioJobState::completed) {
                if (info.phase)
                    state.shared_phase = SharedPhaseAnalysis{info.phase, it->project, it->label, it->agent,
                                                              it->startedUnixMs, juce::Time::currentTimeMillis()};
                it = phase_jobs.erase(it);
            } else if (info.state == AudioJobState::failed || info.state == AudioJobState::cancelled ||
                       info.state == AudioJobState::expired) {
                it = phase_jobs.erase(it);
            } else ++it;
        } catch (const Error&) {
            it = phase_jobs.erase(it);
        }
    }
}

void LiveSession::ensure_phase_slot() {
    service_phase();
    if (phase_jobs.size() >= 64)
        throw Error(ErrorCode::limit, "At most 64 phase jobs are waiting; wait for one to finish or cancel one");
}

std::string LiveSession::start_phase(std::shared_ptr<const Project> project, PhaseRequest request, std::string startedBy,
                                     bool agent) {
    ensure_phase_slot();
    const auto snapshot = project;
    AudioJobInfo admitted;
    try {
        admitted = audio.submit_phase({}, platform::LocalPipe::random_id(), std::move(project), std::move(request));
    } catch (const AudioBusy& full) {
        const bool active = full.active >= AudioJobs::active_limit;
        throw Error(ErrorCode::limit, active
            ? "At most " + std::to_string(AudioJobs::active_limit) + " audio jobs run or wait; wait for one to end or cancel one"
            : "At most " + std::to_string(AudioJobs::entry_limit) + " audio jobs are kept; release a finished one");
    }
    phase_jobs.push_back({admitted.id, {}, std::move(startedBy), snapshot, juce::Time::currentTimeMillis(), agent, state.generation});
    return admitted.id;
}

void LiveSession::cancel_phase(const std::string& id, const std::string& owner) {
    audio.cancel(owner, id, AudioJobKind::analysis);
}

AudioJobInfo LiveSession::phase_status(const std::string& id) const {
    return audio.status({}, id, AudioJobKind::analysis);
}

void LiveSession::tick() {
    service_phase();
    if (!pipe) return;
    std::shared_ptr<Exchange> job;
    {
        std::scoped_lock lock(mailbox_lock);
        job.swap(mailbox);
    }
    try {
        synchronize();
        if (job && state.opening)
            throw LiveError{"busy", "KJ is opening a project. Nothing was done. Try again in a few seconds", nullptr,
                            object({{"retryAfterSeconds", 2}})};
        if (job) job->result.set_value(dispatch(job->request));
    } catch (const Error& error) {
        if (job) job->result.set_value(refusal(job->request, error));
    } catch (const LiveError& error) {
        if (job) job->result.set_value(failure(job->request.id, error.code, error.message.c_str(), error.reason, error.details));
    } catch (const std::exception&) {
        if (job) job->result.set_value(failure(job->request.id, "internal", "Could not execute the live request"));
    }
    if (state.opening) return;
    scripts.service([this](const auto& run, auto commands) { return commit_script(run, commands); });
    advance_import();
    advance_file();
    advance_export();
    service_phase();
}

namespace {
// `kept` says why KJ kept a moment by itself. Null for one that somebody named.
var checkpoint_info(const Checkpoint& entry) {
    juce::Array<var> parents;
    for (const auto& parent : entry.parents) parents.add(juce::String(parent));
    return object({{"id", juce::String(entry.id)}, {"parents", parents}, {"snapshot", juce::String(entry.snapshot)},
        {"name", juce::String(entry.name)}, {"author", juce::String(entry.author)},
        {"createdUtcMs", juce::String(std::to_string(entry.created))},
        {"kept", entry.moment == Moment::none ? var() : var(moment_name(entry.moment).data())}});
}

std::shared_ptr<ProjectStorage> history_writer(const WorkspaceState& state) {
    auto writer = state.writer();
    if (!writer) throw LiveError{"writer_required", "Save a writable project first"};
    return writer;
}

void require_media(const Project& project) {
    for (const auto& asset : project.assets)
        if (asset.availability() != AssetAvailability::available)
            throw Error(ErrorCode::missing, "Historical audio is unavailable");
}
} // namespace

juce::var LiveSession::history_result(const Request& r, unsigned scopes, const std::string& client) {
    if (r.method == history_discover) {
        return object({{"historyVersion", history_version}, {"operations", history_catalog(scopes)}, {"pageLimit", page_limit},
            {"nameBytes", int(max_version_name_bytes)}, {"maxVariants", int(max_variants)},
            {"maxCheckpoints", int(max_checkpoints)}, {"snapshotQueries", true}, {"checkpointRender", true},
            {"errors", juce::Array<var>{"permission", "writer_required", "conflict", "busy",
                                         "invalid", "missing", "limit", "format", "io"}},
            {"preconditions", "Saved writer, working base and context token. KJ keeps the working music before create/select/open. "
                              "Open/select are one undo step and keep the session."}});
    }
    if (!(scopes & scope_for(r.operation->permission))) throw missing_scope(r.operation->permission, scopes, std::string("Missing history permission: ") + r.operation->permission);
    if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "Working revision changed");
    const auto writer = history_writer(state);
    const auto history = writer->versions();
    const auto token = ProjectStorage::history_token(history, state.history_epoch);
    const auto& action = r.action;
    if (action != "context" && token != r.token) throw Error(ErrorCode::conflict, "History changed");
    const auto head = [&](const std::string& name) -> std::string {
        const auto it = std::ranges::find(history.variants, name, &Variant::name);
        if (it == history.variants.end()) throw Error(ErrorCode::missing, "Unknown variant");
        return it->head;
    };
    const auto lookup = [&](const std::string& id) -> const Checkpoint& {
        if (!opaque_id(id)) throw Error(ErrorCode::invalid, "Invalid checkpoint");
        const auto it = std::ranges::find(history.checkpoints, id, &Checkpoint::id);
        if (it == history.checkpoints.end()) throw Error(ErrorCode::missing, "Unknown checkpoint");
        return *it;
    };
    const auto current = history.variants.empty() ? std::string{} : head(history.current);
    const auto& working = *state.view.project;
    if (action == "context") {
        juce::Array<var> waiting;
        for (const auto& moment : state.waiting_moments())
            waiting.add(object({{"name", juce::String::fromUTF8(moment.name.c_str())}, {"kept", var(moment_name(moment.why).data())},
                                {"createdUtcMs", juce::String(std::to_string(moment.created))}}));
        return object({{"revision", number(r.base)}, {"token", juce::String(token)},
            {"activeVariant", juce::String(history.current)}, {"head", juce::String(current)},
            {"openedFrom", juce::String(state.version_base)}, {"workingSnapshot", juce::String(ProjectStorage::snapshot_id(working))},
            {"dirty", state.dirty()}, {"generation", number(state.generation)}, {"busy", state.history_busy()},
            {"waitingMoments", waiting}});
    }
    if (action == "checkpoints")
        return page(r.base, history.checkpoints, r.offset, r.count, [&](const Checkpoint& entry) {
            auto info = checkpoint_info(entry);
            info.getDynamicObject()->setProperty("thinned", history.thinned.contains(entry.id));
            return info;
        });
    if (action == "variants")
        return page(r.base, history.variants, r.offset, r.count, [&](const Variant& line) {
            return object({{"name", juce::String(line.name)}, {"head", juce::String(line.head)},
                           {"active", line.name == history.current}});
        });
    if (action == "compare") {
        (void) lookup(r.checkpoint);
        const auto before = writer->open_version(r.checkpoint);
        std::ostringstream out;
        if (r.destination == "working") {
            write_project_diff(out, diff_projects(before, working));
        } else {
            (void) lookup(r.destination);
            write_project_diff(out, diff_projects(before, writer->open_version(r.destination)));
        }
        auto result = juce::JSON::parse(juce::String::fromUTF8(out.str().c_str()));
        result.getDynamicObject()->setProperty("from", juce::String(r.checkpoint));
        result.getDynamicObject()->setProperty("against", juce::String(r.destination));
        result.getDynamicObject()->setProperty("revision", number(r.base));
        return result;
    }
    if (action == "combine") {
        // HISTORY-002 (ADR-042): a plan of public operations pinned to the working revision; nothing is written.
        (void) lookup(r.checkpoint);
        (void) lookup(r.destination);
        std::ostringstream out;
        write_combine_plan(out, combine_projects(writer->open_version(r.checkpoint), working,
                                                 writer->open_version(r.destination), r.take, state.devices, application_media_services()));
        auto result = juce::JSON::parse(juce::String::fromUTF8(out.str().c_str()));
        result.getDynamicObject()->setProperty("base", juce::String(r.checkpoint));
        result.getDynamicObject()->setProperty("theirs", juce::String(r.destination));
        result.getDynamicObject()->setProperty("revision", number(r.base));
        return result;
    }
    if (action == "inspect") {
        auto result = checkpoint_info(lookup(r.checkpoint));
        const auto project = writer->open_version(r.checkpoint);
        auto* info = result.getDynamicObject();
        info->setProperty("projectName", juce::String(project.name));
        info->setProperty("trackCount", int(project.tracks.size()));
        info->setProperty("assetCount", int(project.assets.size()));
        info->setProperty("mediaAvailable", std::ranges::all_of(project.assets, [](const AudioAsset& asset) {
            return asset.availability() == AssetAvailability::available;
        }));
        return result;
    }

    state.require_synchronized();
    if (state.history_busy()) throw LiveError{"busy", "Finish pending desktop edits first"};
    const auto protect = [&](const std::string& reason) {
        require_media(working);
        state.keep_moment(Moment::change_music, reason);
        // Check the actual stored document and media, not just the head metadata.
        const auto held = state.origin();
        require_media(writer->open_version(held.opened.empty() ? held.checkpoint : held.opened));
    };
    std::string id;
    bool changed = true;
    if (action == "checkpoint") {
        require_media(working);
        changed = !state.version_base.empty();
        id = state.name_moment(r.name_arg, client).id;
        changed = changed || id != current;
    } else if (action == "create") {
        protect("Before trying " + r.name_arg);
        writer->create_variant(r.name_arg, state.version_base);
        state.version_base.clear();
    } else if (action == "rename") state.rename_variant(r.name_arg, r.destination);
    else if (action == "remove") writer->remove_variant(r.name_arg);
    else if (action == "select" || action == "open") {
        const bool selecting = action == "select";
        id = selecting ? head(r.name_arg) : r.checkpoint;
        if (id.empty()) throw Error(ErrorCode::missing, "Variant has no checkpoint");
        // The protected music is this one already.
        changed = selecting ? !state.version_base.empty() || history.current != r.name_arg : state.version_base != id;
        if (changed) {
            protect(selecting ? "Before switching to " + r.name_arg : "Before going back");
            auto target = writer->open_version(id);
            require_media(target);
            if (selecting) state.switch_music(std::move(target), {r.name_arg, id, {}}, variant_step(r.name_arg));
            else state.switch_music(std::move(target), {history.current, {}, id}, "Open Version");
        }
    } else throw LiveError{"method", "Unknown history operation"};
    if (changed) ++state.history_epoch;
    state.history_changed();
    return object({{"revision", number(state.view.revision)}, {"changed", changed}, {"created", juce::Array<var>{}},
        {"checkpoint", juce::String(id)}});
}

juce::var LiveSession::dispatch(Request& r) {
    constexpr auto approval_seconds = static_cast<int>(std::chrono::seconds(approval_window).count());
    const auto reply = [&r](var result) {
        if (!r.checkpoint.empty() && r.method != history_invoke)
            result.getDynamicObject()->setProperty("checkpoint", juce::String(r.checkpoint));
        return success(r.id, std::move(result));
    };
    if (r.method == hello) {
        return reply(with_versions(object({{"protocol", int(protocol)}, {"apiVersion", int(api_version)},
            {"session", juce::String(session_id)}, {"endpoint", juce::String(platform::LocalPipe::endpoint())},
            {"runtimeVersion", 1}, {"audioVersion", 1},
            // Not named "...Version": clients read those as protocol extensions and refuse any value but 1.
            {"product", product_build()}})));
    }
    if (r.session != session_id) throw LiveError{"session", "The requested session is no longer open"};
    if (r.method == request_access || r.method == request_scopes) {
        if (pairing || grants.size() >= 4) throw LiveError{"busy", "No pairing slot is available"};
        pairing = Pairing{platform::LocalPipe::random_id(), r.label, r.pid, r.scopes, platform::ProcessWatch::open(r.pid)};
        pairing_deadline = grant_now() + approval_window;
        return reply(object({{"ticket", juce::String(pairing->ticket)}, {"approvalSeconds", approval_seconds}}));
    }
    if (pairing && same_ticket(r.credential, pairing->ticket)) {
        // The requester can withdraw its own request, which frees the pairing slot at once.
        if (r.method != disconnect) throw LiveError{"pending", "Awaiting musician approval"};
        pairing.reset();
        return reply(object({{"disconnected", true}}));
    }
    const auto found = std::ranges::find_if(grants, [&](const Grant& grant) {
        return same_ticket(grant.client.ticket, r.credential);
    });
    if (found == grants.end()) {
        const auto previous = std::ranges::find_if(lost, [&](const LostGrant& grant) {
            return same_ticket(grant.ticket, r.credential);
        });
        throw LiveError{"unauthorized", "A valid grant is required", previous == lost.end() ? nullptr : previous->reason};
    }
    auto& grant = *found;
    const auto required = scope_for(methods[r.method].permission);
    if (required && !(grant.scopes & required)) throw missing_scope(methods[r.method].permission, grant.scopes);
    r.granted = grant.scopes;
    require_library(r.commands, r.granted, state.presets);
    if (r.method == disconnect) {
        transport.revoke_intent(grant.client.ticket);
        audio.discard(grant.client.ticket);
        drop_requests_for(grant.client.ticket);
        grants.erase(found);
        return reply(object({{"disconnected", true}}));
    }
    if (!r.checkpoint.empty() && !(grant.scopes & scope_for("history.read")))
        throw missing_scope("history.read", grant.scopes, "Historical access requires history.read");
    if (r.method == history_discover || (r.operation && !r.operation->mutation))
        return reply(history_result(r, grant.scopes, grant.client.label));
    if (r.method >= audio_discover) return dispatch_audio(r, grant);
    const auto& snapshot = state.view;
    if (r.method == assets_import || r.method == assets_import_files) {
        if (r.base != snapshot.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
        if (import_request || file_request) throw LiveError{"busy", "Another confirmation is pending"};
        const bool batch = r.method == assets_import_files;
        auto request = std::make_unique<PendingImport>();
        request->info = {platform::LocalPipe::random_id(), grant.client.label, grant.client.pid, {}};
        request->owner = grant.client.ticket;
        request->base = r.base;
        request->batch = batch;
        request->approved = grant.allow_all;
        std::vector<ImportProblem> problems;
        for (std::size_t i = 0; i < r.import_files.size(); ++i) {
            const auto& file = r.import_files[i];
            try {
                auto staged = StagedAudioImport::inspect(
                    std::filesystem::path(std::u8string(file.path.begin(), file.path.end())), true, true);
                const auto& info = staged.info();
                const auto path = info.absolute_path.u8string();
                request->info.files.push_back({std::string(reinterpret_cast<const char*>(path.data()), path.size()),
                    info.bytes, info.format, file.name});
                request->staged.push_back(std::move(staged));
            } catch (const Error& error) {
                if (!batch) throw;
                problems.push_back({i, file.path, code_name(error.code).data(), error.what()});
            }
        }
        if (!problems.empty()) throw refuse_files(problems, r.import_files.size());
        // Every file is held in memory until the shared commit.
        if (const auto bytes = request->info.bytes(); bytes > max_audio_asset_bytes)
            throw LiveError{"limit", "The files of this import hold " + std::to_string(bytes) + " bytes, at most " +
                                std::to_string(max_audio_asset_bytes) + " fit in one request. Import them in several",
                            nullptr, limit_details("importBytes", std::to_string(bytes), std::to_string(max_audio_asset_bytes))};
        const auto describe = [](const ImportRequest::File& file) {
            return object({{"path", utf8(file.path)}, {"bytes", static_cast<juce::int64>(file.bytes)},
                {"format", juce::String(file.format)}, {"name", utf8(file.name)}});
        };
        auto result = batch ? object({{"bytes", static_cast<juce::int64>(request->info.bytes())}})
                            : describe(request->info.files.front());
        auto& out = *result.getDynamicObject();
        if (batch) {
            juce::Array<var> files;
            for (const auto& file : request->info.files) files.add(describe(file));
            out.setProperty("files", files);
        }
        out.setProperty("state", "pending");
        out.setProperty("importId", juce::String(request->info.id));
        out.setProperty("approvalSeconds", approval_seconds);
        import_request = std::move(request);
        import_deadline = grant_now() + approval_window;
        return reply(result);
    }
    if (r.method == assets_import_status) {
        if (import_request && import_request->info.id == r.audio_id && same_ticket(import_request->owner, grant.client.ticket))
            return reply(object({{"state", "pending"}, {"importId", juce::String(r.audio_id)}}));
        const auto outcome = std::ranges::find_if(import_outcomes, [&](const RequestOutcome& item) {
            return item.id == r.audio_id && same_ticket(item.owner, grant.client.ticket);
        });
        if (outcome == import_outcomes.end()) throw Error(ErrorCode::missing, "Unknown audio import request");
        if (outcome->state == "completed") return reply(outcome->result);
        return failure(r.id, outcome->error_code, outcome->error_message.c_str(), nullptr, outcome->error_details);
    }
    if (r.method == assets_import_cancel) {
        if (import_request && import_request->info.id == r.audio_id && same_ticket(import_request->owner, grant.client.ticket)) {
            const auto id = import_request->info.id;
            const auto owner = import_request->owner;
            import_request.reset();
            record_outcome(import_outcomes, {id, owner, "cancelled", "cancelled", "Audio import was cancelled", {}});
            return reply(object({{"cancelled", true}}));
        }
        return reply(object({{"cancelled", false}}));
    }
    if (r.scripting()) return dispatch_script(r, grant);
    if ((r.method >= project_save && r.method <= files_cancel) || r.method == preset_export || r.method == preset_import)
        return dispatch_files(r, grant);
    std::optional<Project> stored;
    if (!r.checkpoint.empty() && r.method != history_invoke) {
        if (r.base != snapshot.revision) throw Error(ErrorCode::conflict, "Working revision changed");
        stored.emplace(history_writer(state)->open_version(r.checkpoint));
    }
    const auto& project = stored ? *stored : *snapshot.project;
    // One bounded list keyed by channel and slot, independent of page offsets.
    // Never attach the running workspace to a historical snapshot.
    const auto with_hosting = [&](var result) {
        if (stored) return result;
        juce::Array<var> records;
        for (const auto& h : transport.hosting(project))
            records.add(object({{"channelId", number(h.channel)}, {"slotId", number(h.slot.value)},
                {"type", juce::String(h.type)}, {"generation", number(h.generation)},
                {"mode", h.mode}, {"state", h.state}, {"reason", h.reason},
                {"faults", number(h.faults)}, {"underruns", number(h.underruns)}, {"restartable", h.restartable},
                {"loadPercent", h.load ? var(load_percent(h.load->average)) : var{}},
                {"worstLoadPercent", h.load ? var(load_percent(h.load->worst)) : var{}}}));
        result.getDynamicObject()->setProperty("hostingVersion", 1);
        result.getDynamicObject()->setProperty("hosting", records);
        juce::Array<var> editors;
        for (const auto& editor : state.editors())
            editors.add(object({{"channelId", number(editor.channel)}, {"slotId", number(editor.slot)},
                {"type", juce::String(editor.type)}, {"state", editor.status()},
                {"reason", editor.reason()}, {"pending", editor.pending}}));
        result.getDynamicObject()->setProperty("editorVersion", 1);
        result.getDynamicObject()->setProperty("editors", editors);
        return result;
    };
    if (r.method == permissions)
        return reply(object({{"session", juce::String(session_id)}, {"apiVersion", int(api_version)},
            {"runtimeVersion", 1}, {"permissions", scope_list(grant.scopes)}, {"confirmationRequired", !grant.allow_all}}));
    if (r.method == runtime_discover)
        return reply(object({{"runtimeVersion", 1}, {"methods", methods_for(grant.scopes, runtime_discover, audio_discover)}}));
    if (r.method == transport_status) return reply(runtime_status(transport, state, session_id));
    if (r.method == midi_outputs) {
        juce::Array<var> ports;
        for (const auto& port : transport.midi.outputs.rows)
            ports.add(object({{"id", juce::String(port.id)}, {"name", juce::String(port.name)},
                {"connected", port.connected}, {"enabled", port.enabled}, {"opened", port.opened},
                {"active", port.active}, {"offsetMs", port.offset}, {"clock", port.clock}}));
        return reply(object({{"session", juce::String(session_id)}, {"version", 1}, {"outputs", ports}}));
    }
    if (r.method == midi_inputs) {
        juce::Array<var> inputs;
        for (const auto& port : transport.midi.rows)
            inputs.add(object({{"id", juce::String(port.id)}, {"name", juce::String(port.name)},
                {"connected", port.connected}, {"enabled", port.enabled}, {"opened", port.opened}, {"active", port.active}}));
        return reply(object({{"session", juce::String(session_id)}, {"version", 1}, {"inputs", inputs}}));
    }
    if (r.method == device_status) {
        const auto device = transport.device_status();
        return reply(object({{"session", juce::String(session_id)},
            {"state", device.rate ? "active" : device.failed ? "failed" : device.attempted ? "inactive" : "uninitialized"},
            {"available", device.outputs != 0}, {"sampleRateHz", int(device.rate)}, {"blockFrames", int(device.block)},
            {"outputChannels", int(device.outputs)}, {"inputChannels", int(transport.input_count())}, {"playbackReady", device.ready},
            {"roundTrip", object({{"frames", static_cast<juce::int64>(transport.round_trip())},
                {"source", transport.measured_round_trip ? "measured" : "reported"},
                {"offsetFrames", static_cast<juce::int64>(transport.recording_offset)}})},
            {"monitoring", transport.monitoring()},
            {"multicore", multicore_status(transport)},
            {"error", device.failed ? var("device") : var{}}}));
    }
    if (r.method >= transport_play && r.method <= transport_restart_instrument) {
        if (r.id == grant.last_runtime && r.raw == grant.runtime_request && !grant.runtime_response.isVoid())
            return grant.runtime_response;
        if (r.id <= grant.last_runtime) throw LiveError{"duplicate_request", "Runtime request ID was already used"};
        grant.runtime_request = r.raw;
        grant.runtime_response = var{};
        grant.last_runtime = r.id;
        if (r.method == transport_restart_effect || r.method == transport_restart_instrument) {
            if (!(grant.scopes & project_read))
                throw missing_scope("project.read", grant.scopes, "Device identity requires project.read");
            if (!transport.restart_device(snapshot.project, r.parent, SlotId{r.slot}, r.name_arg, r.instance_generation))
                grant.runtime_response = failure(r.id, "conflict", "Device unavailable, healthy, busy or stale. Refresh hosting.");
            else grant.runtime_response = reply(with_hosting(object({{"accepted", true},
                {"session", juce::String(session_id)}, {"revision", number(snapshot.revision)}})));
            return grant.runtime_response;
        }
        constexpr std::array actions{TransportAction::play, TransportAction::pause,
            TransportAction::stop, TransportAction::seek};
        static_assert(actions.size() == transport_seek - transport_play + 1);
        const auto before = transport.observation().generation;
        const auto was_pending = transport.pending_play();
        const auto prior_loop = transport.loop_tempo();
        const auto result = r.method == transport_pattern_loop
            ? transport.loop_pattern(PatternId{r.parent}, snapshot.project, r.loop_tempo)
            : transport.control({actions[r.method - transport_play], r.position}, snapshot.project);
        if (transport.pending_play() && (!was_pending || r.method == transport_pattern_loop))
            transport.bind_intent(grant.client.ticket);
        switch (result) {
        case TransportError::outside_extent:
            grant.runtime_response = failure(r.id, "invalid", "Seek must be within the project extent"); break;
        case TransportError::empty:
            grant.runtime_response = failure(r.id, "empty", "The project has no playback extent"); break;
        case TransportError::device:
            grant.runtime_response = failure(r.id, "device", "No usable audio output"); break;
        case TransportError::plan:
            grant.runtime_response = failure(r.id, "plan", "No usable playback plan"); break;
        case TransportError::recording:
            grant.runtime_response = failure(r.id, "recording", "A recording is running. Stop it first"); break;
        case TransportError::none:
            grant.runtime_response = reply(object({{"accepted", true},
                {"changed", before != transport.observation().generation || was_pending != transport.pending_play() ||
                            prior_loop != transport.loop_tempo()},
                {"transport", runtime_status(transport, state, session_id)}})); break;
        }
        return grant.runtime_response;
    }
    if (r.method == describe) {
        // Where the next new file goes. A client that may write none does not learn the musician's folders.
        var destination;
        if (grant.scopes & (scope_for("project.save") | scope_for("audio.export") | scope_for("presets.manage"))) {
            const auto own = own_folder();
            destination = object({{"folder", utf8(path_text(own.empty() ? file_actions.projects_folder() : own))},
                {"belongsToProject", !own.empty()}, {"confirmationRequired", !grant.allow_all || own.empty()}});
        }
        return reply(with_hosting(object({{"session", juce::String(session_id)}, {"apiVersion", int(api_version)},
            {"projectName", utf8(state.display_name())}, {"storedName", utf8(project.name)}, {"revision", number(snapshot.revision)},
            {"milliBpm", int(project.initial_tempo())}, {"initialMilliBpm", int(project.initial_tempo())},
            {"variableTempo", project.tempos.size() > 1}, {"trackCount", int(project.tracks.size())},
            {"sourceCount", int(project.sources.size())}, {"dirty", state.dirty()},
            {"fileName", state.path.empty() ? var{} : utf8(path_text(state.path.filename()))},
            {"saveAsRequired", state.save_as_required()}, {"destination", destination},
            {"markerCount", int(project.markers.size())},
            {"patternCount", int(project.patterns.size())}, {"patternPlacementCount", int(project.pattern_placements.size())},
            {"canUndo", state.history_available(false)}, {"canRedo", state.history_available(true)},
            {"undoStep", juce::String::fromUTF8(state.step_name(false).c_str())},
            {"redoStep", juce::String::fromUTF8(state.step_name(true).c_str())},
            {"soloTracks", soloed_tracks(project)},
            {"permissions", scope_list(grant.scopes)}, {"confirmationRequired", !grant.allow_all}})));
    }
    if (r.method >= discover && r.method <= discover_routing) {
        constexpr std::array profiles{Discovery::legacy, Discovery::timing, Discovery::production, Discovery::devices,
                                      Discovery::assets, Discovery::patterns, Discovery::routing};
        return reply(discovery(grant.scopes, state.devices, profiles[r.method - discover]));
    }
    if (r.method == selection) {
        ValueMap fields{{"revision", {snapshot.revision}}};
        std::ranges::move(selection_fields(state, page_limit), std::back_inserter(fields));
        return reply(client_value({std::move(fields)}));
    }
    if (r.method == changes) {
        if (r.count == 0 || r.count > page_limit) throw Error(ErrorCode::invalid, "Invalid page range");
        return reply(revision_changes(state, r.base, {r.offset, r.count, 32}));
    }
    if (((r.method >= tracks && r.method <= presets_list) || r.method == preset_save || r.method == transport_meters) &&
        r.base != snapshot.revision)
        throw Error(ErrorCode::conflict, "The observed revision changed");
    if (r.method >= tracks && r.method <= automation_list && r.method != plugins_list) {
        const auto rows = project_rows(methods[r.method].query_kind, project, state.devices, r.parent, r.channel_filter, r.device_filter);
        auto result = page(snapshot.revision, rows, r.offset, r.count, client_value);
        if (r.method == production_tracks || r.method == device_tracks || r.method == resource_tracks) {
            const auto historical = r.method == production_tracks;
            const auto include_audio = r.method == resource_tracks;
            result.getDynamicObject()->setProperty("master", object({{"gain", project.master_gain}}));
            std::ostringstream descriptors;
            write_instrument_types(descriptors, state.devices, historical, include_audio, page_device_budget);
            result.getDynamicObject()->setProperty("instrumentTypes", juce::JSON::parse(juce::String(descriptors.str())));
        }
        return reply(r.method == resource_tracks || r.method == routing_list ? with_hosting(result) : result);
    }
    if (r.method == transport_latency) {
        if (!(grant.scopes & project_read)) throw missing_scope("project.read", grant.scopes, "Mix edge addresses require project.read");
        const auto report = transport.latency_report();
        const auto status = transport.latency_status();
        juce::Array<var> tracks, groups, inserts;
        for (const auto& edge : report.tracks) {
            juce::Array<var> sends;
            for (const auto& send : edge.sends) sends.add(object({{"id", number(send.id)}, {"delayFrames", number(send.delay)}}));
            tracks.add(object({{"id", number(edge.id)}, {"inputFrames", number(edge.input)}, {"chainFrames", number(edge.chain)},
                {"outputDelayFrames", number(edge.output_delay)},
                {"sendDelayFrames", number(edge.sends.empty() ? 0 : edge.sends.front().delay)}, {"sends", sends}}));
        }
        for (const auto& edge : report.groups)
            groups.add(object({{"id", number(edge.id)}, {"inputFrames", number(edge.input)}, {"chainFrames", number(edge.chain)},
                {"outputDelayFrames", number(edge.output_delay)}}));
        for (const auto& insert : report.inserts)
            inserts.add(object({{"ownerId", number(insert.owner)}, {"slotId", number(insert.slot)},
                {"latencyFrames", number(insert.latency)}}));
        return reply(object({{"session", juce::String(session_id)}, {"revision", number(transport.active_revision())},
            {"available", report.available}, {"sampleRateHz", int(report.rate)},
            {"latencyFrames", number(report.latency)}, {"maximumFrames", number(playback_max_compensation_frames)},
            {"state", status.state}, {"historyClears", number(status.clears)},
            {"timingChanges", number(status.timing_faults)},
            {"poolBytes", number(live_compensation_pool().used())},
            {"poolCapacityBytes", number(live_compensation_pool().capacity())},
            {"master", object({{"inputFrames", number(report.master_input)}, {"chainFrames", number(report.master_chain)}})},
            {"tracks", tracks}, {"groups", groups}, {"inserts", inserts}}));
    }
    if (r.method == transport_meters) {
        if (!(grant.scopes & project_read)) throw missing_scope("project.read", grant.scopes, "Track meter addresses require project.read");
        const auto readings = [](const Transport::MeterReading& meter) {
            return object({{"leftPeakLinear", meter.peak.left}, {"rightPeakLinear", meter.peak.right},
                           {"clipping", meter.clipping}});
        };
        auto result = page(snapshot.revision, project.tracks, r.offset, r.count, [&](const Track& track) {
            auto entry = readings(transport.meter(track.id));
            entry.getDynamicObject()->setProperty("id", number(track.id.value));
            return entry;
        });
        result.getDynamicObject()->setProperty("master", readings(transport.meter()));
        // ADR-067: what the running effects measure. The first page has all of them.
        juce::Array<var> measured;
        for (const auto& lane : r.offset ? std::span<const std::shared_ptr<ProcessorLane>>{} : transport.effect_lanes()) {
            const auto values = Transport::recent_readings(*lane);
            const auto spectra = transport.spectra(*lane);
            const auto* insert = values || !spectra.empty() ? DeviceHosting::find_insert(project, lane->owner, lane->slot) : nullptr;
            const auto* provider = insert ? state.devices.processor_effect(insert->type) : nullptr;
            if (!provider) continue;
            auto named = object({});
            for (std::size_t i = 0; values && i < provider->readings.size(); ++i)
                named.getDynamicObject()->setProperty(juce::Identifier(juce::String(std::string(provider->readings[i].id))), (*values)[i]);
            auto entry = object({{"channelId", number(lane->owner)}, {"slotId", number(lane->slot.value)},
                                 {"type", juce::String(insert->type)}, {"readings", named}});
            if (!spectra.empty()) {
                // ADR-072: third-octave levels in dBFS from 20 Hz to 20 kHz.
                auto shown = object({});
                for (std::size_t i = 0; i < std::min(spectra.size(), provider->signals.size()); ++i) {
                    juce::Array<var> levels;
                    for (const auto level : spectra[i]) levels.add(std::round(level * 10) / 10.0);
                    shown.getDynamicObject()->setProperty(juce::Identifier(juce::String(std::string(provider->signals[i].id))), levels);
                }
                entry.getDynamicObject()->setProperty("spectra", shown);
            }
            measured.add(entry);
        }
        if (!r.offset) result.getDynamicObject()->setProperty("effects", measured);
        // ADR-103: the devices of the tracks on this page. The first page also has those of the groups and the master.
        std::set<std::uint64_t> channels;
        for (std::size_t i = r.offset; i < std::min<std::size_t>(project.tracks.size(), std::size_t{r.offset} + r.count); ++i)
            channels.insert(project.tracks[i].id.value);
        if (!r.offset) {
            channels.insert(0);
            for (const auto& group : project.groups) channels.insert(group.id.value);
        }
        juce::Array<var> loads;
        for (const auto& device : transport.loads(project))
            if (channels.contains(device.channel))
                loads.add(object({{"channelId", number(device.channel)}, {"slotId", number(device.slot.value)},
                    {"type", juce::String(device.type)}, {"loadPercent", load_percent(device.load.average)},
                    {"worstLoadPercent", load_percent(device.load.worst)}}));
        result.getDynamicObject()->setProperty("loads", loads);
        result.getDynamicObject()->setProperty("multicore", multicore_status(transport));
        result.getDynamicObject()->setProperty("generation", number(transport.observation().generation));
        return reply(result);
    }
    if (r.method == timing_position) {
        auto result = object({{"revision", number(snapshot.revision)}});
        for (const auto& [name, value] : kj::timing_position(project, r.position, r.sample_rate))
            result.getDynamicObject()->setProperty(juce::Identifier(juce::String(name)), client_value(value));
        return reply(result);
    }
    if (r.method == device_describe) {
        std::ostringstream data;
        write_device_description(data, state.devices, r.name_arg, r.offset, r.count, r.device_filter);
        auto result = juce::JSON::parse(juce::String::fromUTF8(data.str().c_str()));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method == device_query) {
        std::ostringstream data;
        write_device_query(data, project, state.devices, r.parent, r.slot, r.device_operation, r.device_arguments,
                           [&](const DeviceOperation& operation) {
                               if (operation.reads_audio && !(grant.scopes & scope_for("audio.analyze")))
                                   throw missing_scope("audio.analyze", grant.scopes, "This device query reads audio and requires audio.analyze");
                           });
        auto result = juce::JSON::parse(juce::String(data.str()));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method == item_instrument) {
        if (!(grant.scopes & scope_for("audio.analyze")))
            throw missing_scope("audio.analyze", grant.scopes, "This query reads audio and requires audio.analyze");
        auto result = client_value(item_instrument_value(project, state.devices, r.item));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method == notes_outside_key) {
        std::ostringstream data;
        write_notes_outside_key(data, project, state.devices, TrackId{r.parent}, r.name_arg, r.action, r.offset, r.count,
                                [&](bool reads_audio) {
                                    if (reads_audio && !(grant.scopes & scope_for("audio.analyze")))
                                        throw missing_scope("audio.analyze", grant.scopes,
                                                            "This query reads bound audio and requires audio.analyze");
                                });
        auto result = juce::JSON::parse(juce::String::fromUTF8(data.str().c_str()));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method == notes_key) {
        std::ostringstream data;
        const std::optional<NotesTickRange> key_range = r.render_config.range
            ? std::optional<NotesTickRange>{{r.render_config.range->start, r.render_config.range->end}}
            : std::nullopt;
        write_notes_key(data, project, state.devices, key_range,
                        r.section ? std::string_view(*r.section) : std::string_view{}, r.render_config.tracks,
                        [&](bool reads_audio) {
                            if (reads_audio && !(grant.scopes & scope_for("audio.analyze")))
                                throw missing_scope("audio.analyze", grant.scopes,
                                                    "This query reads bound audio and requires audio.analyze");
                        });
        auto result = juce::JSON::parse(juce::String::fromUTF8(data.str().c_str()));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method == presets_list || (r.method >= preset_save && r.method <= preset_remove)) {
        std::ostringstream data;
        const bool name_sounds = (grant.scopes & scope_for("library.read")) != 0;
        if (r.method == presets_list) {
            if (r.count == 0 || r.count > page_limit) throw Error(ErrorCode::limit, "Preset pages hold between 1 and 128 items");
            write_preset_page(data, state.presets.list(), state.devices, r.device_filter, r.offset, r.count, name_sounds);
        } else if (r.method == preset_save) {
            const auto device = find_device(project, state.devices, r.parent, r.slot);
            if (!device.effective.audio_bindings.empty() && !(grant.scopes & scope_for("library.add")))
                throw missing_scope("library.add", grant.scopes, "This preset keeps its sound in the sample library, which requires library.add");
            write_preset(data, save_device_preset(state.presets, application_sample_library(), r.name_arg, r.slot != 0, project, device.effective,
                                                  device.provider->fingerprint), state.devices, name_sounds);
        } else if (r.method == preset_rename) {
            write_preset(data, state.presets.rename(r.preset, r.name_arg), state.devices, name_sounds);
        } else {
            const auto removed = state.presets.info(r.preset);
            state.presets.remove(r.preset);
            write_preset(data, removed, state.devices, name_sounds);
        }
        auto result = juce::JSON::parse(juce::String::fromUTF8(data.str().c_str()));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method >= library_list && r.method <= library_analyze) {
        auto& library = application_sample_library();
        std::ostringstream data;
        if (r.method == library_add) {
            if (r.base != snapshot.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
            const auto* asset = find_asset(project, r.asset);
            if (!asset || !asset->content) throw Error(ErrorCode::missing, "Audio asset not found, or its audio is unavailable");
            const auto kept = library.add(*asset->content, r.name_arg.empty() ? asset->name : r.name_arg);
            data << "{\"added\":" << (kept.added ? "true" : "false") << ",\"sound\":";
            write_library_sound(data, kept.sound);
            data << '}';
        } else if (r.method == library_set_tag) {
            write_library_sound(data, library.set_tag(r.sound, r.tag, r.name_arg));
        } else if (r.method == library_analyze) {
            const auto sound = library.forget_analysis(r.sound);
            library.start_scan(); // The analysis follows, with this sound first.
            write_library_sound(data, sound);
        } else {
            if (r.method == library_rescan) library.start_scan();
            else if (r.count == 0 || r.count > page_limit) throw Error(ErrorCode::limit, "Library pages hold between 1 and 128 sounds");
            // A rescan answers at once with the state and no sounds.
            write_library_page(data, library, r.library, r.offset, r.method == library_rescan ? 0 : r.count);
        }
        auto result = juce::JSON::parse(juce::String::fromUTF8(data.str().c_str()));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method == device_values || r.method == device_match) {
        const auto device = find_device(project, state.devices, r.parent, r.slot);
        const auto hosted = static_cast<bool>(device.provider->create_inspector);
        const auto parameter = r.method == device_match ? device_parameter_index(*device.provider, r.name_arg) : 0;
        std::ostringstream data;
        bool ready = true;
        if (r.method == device_values) {
            const auto* shown = hosted ? reader.values(*device.provider, device.effective) : nullptr;
            ready = !hosted || shown;
            if (ready) write_device_values(data, device, shown ? std::span<const ParameterDisplay>(*shown) : std::span<const ParameterDisplay>{},
                                           r.offset, r.count, r.device_filter);
        } else {
            const auto* found = hosted ? reader.match(*device.provider, device.effective, parameter, r.device_text) : nullptr;
            ready = !hosted || found;
            if (ready) write_device_match(data, device, parameter, r.device_text, found);
        }
        auto result = ready ? juce::JSON::parse(juce::String::fromUTF8(data.str().c_str())) : object({});
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        result.getDynamicObject()->setProperty("state", ready ? "ready" : "pending");
        return reply(result);
    }
    if (r.method == plugins_list) {
        // Discovered plug-in classes, loaded or not. inserts.add and devices.assign-instrument load an
        // offered type on first use, as choosing it in the desktop does.
        auto offers = state.offers.list ? state.offers.list() : std::vector<DeviceOffer>{};
        return reply(with_hosting(page(snapshot.revision, offers, r.offset, r.count, [&](const DeviceOffer& offer) {
            return client_value({offer_fields(offer, state.devices)});
        })));
    }
    const auto short_receipt = [&](const EditResult& edited, bool candidate) {
        std::ostringstream out;
        write_short_receipt(out, candidate ? snapshot.revision : r.base, edited, candidate, &r.names);
        return juce::JSON::parse(juce::String::fromUTF8(out.str().c_str()));
    };
    const auto with_missing = [](const EditResult& edited, juce::var receipt) {
        if (edited.missing_sounds.empty()) return receipt;
        juce::Array<juce::var> names;
        for (const auto& name : edited.missing_sounds) names.add(utf8(name));
        receipt.getDynamicObject()->setProperty("missingSounds", names);
        return receipt;
    };
    const auto with_alignments = [](const EditResult& edited, juce::var receipt) {
        if (edited.alignments.empty()) return receipt;
        juce::Array<juce::var> reports;
        for (const auto& item : edited.alignments)
            reports.add(object({{"track", juce::String(std::to_string(item.track.value))}, {"regions", number(item.regions)},
                {"lostStartFrames", number(item.lost_start_frames)}, {"lostEndFrames", number(item.lost_end_frames)},
                {"lostPeakDbfs", item.lost_peak_dbfs}}));
        receipt.getDynamicObject()->setProperty("alignments", reports);
        return receipt;
    };
    const auto try_batch = [&](std::span<const Command> commands) {
        load_offered(state, commands);
        return state.preview(commands, r.base, creation_limit);
    };
    if (r.method == preview || r.method == commit) load_offered(state, r.commands);
    // Plug-ins the description names load first, as for a batch.
    const auto plan_description = [&] {
        if (r.base != snapshot.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
        const auto types = plan_types(r.document);
        for (const auto* list : {&types.instruments, &types.effects})
            for (const auto& type : *list) state.offers.ensure(state.devices, type);
        return plan_project(project, r.document, state.devices);
    };
    if (r.method == plan_document) {
        const auto plan = plan_description();
        std::ostringstream out;
        write_project_plan(out, plan);
        auto result = juce::JSON::parse(juce::String::fromUTF8(out.str().c_str()));
        result.getDynamicObject()->setProperty("revision", number(snapshot.revision));
        return reply(result);
    }
    if (r.method == preview) {
        r.resolve_names(try_batch, state.presets);
        const auto candidate = state.preview(r.commands, r.base, creation_limit);
        if (r.brief) return reply(short_receipt(candidate, true));
        return reply(with_alignments(candidate, with_missing(candidate, object({{"revision", number(snapshot.revision)}, {"candidateRevision", number(candidate.state.revision)},
            {"changed", candidate.state.revision != snapshot.revision}, {"created", serialize_ids(candidate.created)},
            {"createdSources", serialize_ids(candidate.created_sources)}, {"createdTiming", serialize_ids(candidate.created_timing)},
            {"createdAssets", serialize_ids(candidate.created_assets)}, {"names", name_map(r.names)},
            {"soloChanged", candidate.solo_changed}}))));
    }
    if (r.replayable()) {
        if (r.id == grant.last_write && r.raw == grant.last_request && !grant.last_response.isVoid())
            return grant.last_response;
        if (r.id <= grant.last_write) throw LiveError{"duplicate_request", "Write request ID was already used"};
        grant.last_request = r.raw;
        grant.last_response = var{};
        grant.last_write = r.id;
        const auto previous = snapshot.revision;
        try {
            if (r.operation) {
                grant.last_response = reply(history_result(r, grant.scopes, grant.client.label));
                return grant.last_response;
            }
            EditResult edited{};
            if (r.method == commit || r.method == apply_document) {
                if (r.method == apply_document) {
                    const auto plan = plan_description();
                    r.commands = plan_commands(plan);
                    r.names = plan.names;
                } else {
                    r.resolve_names(try_batch, state.presets);
                }
                const HistoryStep step{grant.serial, r.step.value_or("")};
                if (r.base == state.view.revision) keep_before(grant);
                edited = state.commit_result(r.commands, r.base, creation_limit, r.step ? &step : nullptr);
            }
            else {
                // Such a step may also change the variant, which only this permission allows (ADR-120).
                if (state.step_changes_music(r.method == redo) && !(grant.scopes & scope_for("history.restore")))
                    throw missing_scope("history.restore", grant.scopes, "This step switches the variant and requires history.restore");
                if (r.base == state.view.revision) keep_before(grant);
                state.history(r.method == redo, r.base);
            }
            if (r.brief) grant.last_response = reply(short_receipt(edited, false));
            else grant.last_response = reply(with_alignments(edited, with_missing(edited, object({{"revision", number(snapshot.revision)},
                {"changed", previous != snapshot.revision}, {"created", serialize_ids(edited.created)},
                {"createdSources", serialize_ids(edited.created_sources)}, {"createdTiming", serialize_ids(edited.created_timing)},
                {"createdAssets", serialize_ids(edited.created_assets)}, {"names", name_map(r.names)},
                {"soloChanged", edited.solo_changed}}))));
            if (r.method == apply_document)
                grant.last_response["result"].getDynamicObject()->setProperty("operationCount", int(r.commands.size()));
        } catch (const LiveError& error) {
            grant.last_response = failure(r.id, error.code, error.message.c_str(), error.reason, error.details);
        } catch (const Error& error) {
            grant.last_response = refusal(r, error);
        }
        return grant.last_response;
    }
    throw LiveError{"method", "Unknown live method"};
}

// SCRIPT-001 (ADR-084). A script works on a private candidate with the grant of its client, and its commit is one edit.
juce::var LiveSession::dispatch_script(const Request& r, Grant& grant) {
    const auto& owner = grant.client.ticket;
    const auto describe = [&](const script::Run& run) {
        std::ostringstream out;
        script::write_run(out, run);
        return success(r.id, juce::JSON::parse(juce::String::fromUTF8(out.str().c_str())));
    };
    if (r.method == script_status) return describe(scripts.find(r.audio_id, owner));
    if (r.method == script_cancel) {
        scripts.cancel(r.audio_id, owner);
        return describe(scripts.find(r.audio_id, owner));
    }
    if (r.method == script_release) {
        scripts.release(r.audio_id, owner);
        return success(r.id, object({{"released", true}}));
    }
    const bool edits = r.method == script_run && r.script.mode == script::Mode::preview;
    if (edits && !(grant.scopes & project_write))
        throw missing_scope("project.write", grant.scopes, "A script that edits requires project.write. Mode read only reads");
    if (r.id == grant.last_write && r.raw == grant.last_request && !grant.last_response.isVoid()) return grant.last_response;
    if (r.id <= grant.last_write) throw LiveError{"duplicate_request", "Write request ID was already used"};
    grant.last_request = r.raw;
    grant.last_response = var{};
    grant.last_write = r.id;
    try {
        if (r.method == script_commit) {
            keep_before(grant);
            grant.last_response = describe(scripts.commit(r.audio_id, owner, [this](const auto& run, auto commands) { return commit_script(run, commands); }));
            return grant.last_response;
        }
        if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
        script::RunRequest request;
        request.id = platform::LocalPipe::random_id();
        request.owner = owner;
        if (r.step) request.step = *r.step;
        request.base = state.view;
        request.request = r.script;
        request.publish = r.publish;
        request.needs_preparation = [&devices = state.devices, &presets = state.presets, scopes = grant.scopes](const Command& command) {
            if (!(scopes & scope_for("library.read")) && uses_library(command, presets))
                throw Error(ErrorCode::invalid, "Using a sound of the library requires library.read");
            const auto* type = named_device(command);
            return type && !DeviceOffers::loaded(devices, *type);
        };
        request.prepare = [this](const Command& command) { load_offered(state, {&command, 1}); };
        request.admit = [scopes = grant.scopes](const DeviceOperation& operation) {
            if (operation.reads_audio && !(scopes & scope_for("audio.analyze")))
                throw Error(ErrorCode::invalid, "This device query reads audio and requires audio.analyze");
        };
        request.domain = &transport.domain();
        request.admit_listening = [scopes = grant.scopes](script::Listening what) {
            const bool renders = what == script::Listening::render;
            if (!(scopes & (renders ? audio_render_scope : scope_for("audio.analyze"))))
                throw Error(ErrorCode::invalid, renders ? "Rendering in a script requires audio.render" : "Measuring in a script requires audio.analyze");
        };
        const auto none = [](const ValueMap& fields) {
            if (!fields.empty()) throw Error(ErrorCode::format, "This query has no fields");
        };
        request.queries["selection"] = [selected = selection_fields(state, std::numeric_limits<std::size_t>::max()), none](const ValueMap& fields) {
            none(fields);
            return Value{selected};
        };
        request.queries["plugins"] = [this, none](const ValueMap& fields) {
            none(fields);
            ValueList rows;
            if (state.offers.list)
                for (const auto& offer : state.offers.list()) rows.push_back({offer_fields(offer, state.devices)});
            return Value{std::move(rows)};
        };
        request.queries["presets"] = [this, name_sounds = (grant.scopes & scope_for("library.read")) != 0](const ValueMap& fields) {
            const auto* type = fields.empty() ? nullptr : find_value(fields, "type");
            const auto* filter = type ? std::get_if<std::string>(&type->data) : nullptr;
            if (fields.size() > 1 || (!fields.empty() && !filter)) throw Error(ErrorCode::format, "Expected only type, the ID of a device type");
            std::ostringstream data;
            write_preset_page(data, state.presets.list(), state.devices, filter ? *filter : std::string{}, 0, std::numeric_limits<std::size_t>::max(),
                              name_sounds);
            return *find_value(std::get<ValueMap>(read_json(data.str()).data), "items");
        };
        if (grant.scopes & scope_for("library.read"))
            request.queries["library"] = [](const ValueMap& fields) {
                LibraryFilter filter;
                for (const auto& [name, value] : fields) {
                    const auto* chosen = std::get_if<std::string>(&value.data);
                    if (!chosen || (name != "text" && name != "folder")) throw Error(ErrorCode::format, "Expected only text and folder, both text");
                    (name == "text" ? filter.text : filter.source) = *chosen;
                }
                std::ostringstream data;
                write_library_page(data, application_sample_library(), filter, 0, max_library_files);
                return *find_value(std::get<ValueMap>(read_json(data.str()).data), "items");
            };
        const auto id = request.id;
        scripts.start(std::move(request));
        grant.last_response = describe(scripts.find(id, owner));
    } catch (const script::RunBusy& busy) {
        grant.last_response = failure(r.id, "busy", "Another script is running", nullptr,
            object({{"step", utf8(busy.step)}, {"elapsedMillis", static_cast<juce::int64>(busy.elapsed.count())}}));
    } catch (const Error& error) {
        grant.last_response = refusal(r, error);
    }
    return grant.last_response;
}

// VARIANT-003: the music as it was before a client changed it for the first time since it was allowed to.
void LiveSession::keep_before(Grant& grant) {
    if (grant.moment_kept || !state.writer()) return;
    grant.moment_kept = true;
    state.hold_moment(Moment::agent, "Before changes by " + grant.client.label);
}

Revision LiveSession::commit_script(const script::Run& run, std::span<const Command> commands) {
    // Its own owner, so two runs with one name stay two undo steps.
    const HistoryStep step{++grant_serial, run.step};
    try {
        return state.commit_result(commands, run.base.revision, {script::max_created, script::max_commands}, &step).state.revision;
    } catch (const EditorConflict& refused) {
        wait_for_editors(run.owner, refused);
        throw;
    }
}

static juce::Array<juce::var> midi_warnings(const Project& project, bool solo = false,
                                             std::span<const TrackId> only = {},
                                             std::span<const std::uint64_t> channels = {}) {
    juce::Array<juce::var> warnings;
    for (const auto& item : external_midi_warnings(project, solo, only, channels))
        warnings.add(object({{"trackId", number(item.channel)}, {"reason", std::string(item.reason).c_str()}}));
    return warnings;
}

juce::var LiveSession::dispatch_files(const Request& r, const Grant& grant) {
    const auto reply = [&r](var result) { return success(r.id, std::move(result)); };
    const auto& owner = grant.client.ticket;
    const bool waiting = file_request && file_request->info.id == r.audio_id && same_ticket(file_request->owner, owner);
    const bool running = running_export && running_export->id == r.audio_id && same_ticket(running_export->owner, owner);
    const bool converting = running_preset && running_preset->id == r.audio_id && same_ticket(running_preset->owner, owner);
    if (r.method == files_status) {
        if (waiting) return reply(file_receipt("pending", r.audio_id, file_request->info.path, file_request->base));
        if (running) {
            constexpr std::array stages{"preparing", "rendering", "finalizing"};
            const auto& task = *running_export->task;
            auto result = file_receipt("running", r.audio_id, task.path, running_export->base);
            if (!running_export->external.isVoid())
                result.getDynamicObject()->setProperty("externalMidiWarnings", running_export->external);
            auto& out = *result.getDynamicObject();
            out.setProperty("stage", stages[static_cast<std::size_t>(task.stage.load(std::memory_order_acquire))]);
            out.setProperty("completedFrames", number(task.completed.load(std::memory_order_relaxed)));
            out.setProperty("totalFrames", number(task.total.load(std::memory_order_relaxed)));
            return reply(result);
        }
        if (converting) return reply(file_receipt("running", r.audio_id, running_preset->path, state.view.revision));
        const auto outcome = std::ranges::find_if(file_outcomes, [&](const RequestOutcome& item) {
            return item.id == r.audio_id && same_ticket(item.owner, owner);
        });
        if (outcome == file_outcomes.end()) throw Error(ErrorCode::missing, "Unknown save or export request");
        if (outcome->state == "completed") return reply(outcome->result);
        return failure(r.id, outcome->error_code, outcome->error_message.c_str());
    }
    if (r.method == files_cancel) {
        if (running) return reply(object({{"cancelled", running_export->task->control.cancel()}}));
        if (waiting) {
            const auto* message = file_words(file_request->info.kind).cancelled;
            file_request.reset();
            record_outcome(file_outcomes, {r.audio_id, owner, "cancelled", "cancelled", message, {}});
        }
        if (converting) {
            running_preset.reset();
            record_outcome(file_outcomes, {r.audio_id, owner, "cancelled", "cancelled", "The preset file was cancelled", {}});
        }
        return reply(object({{"cancelled", waiting || converting}}));
    }

    const auto ask = [&](std::unique_ptr<PendingFile> request) {
        auto result = file_receipt("pending", request->info.id, request->info.path, state.view.revision);
        if (request->project) {
            const auto warnings = midi_warnings(*request->project, request->options.wave.solo, request->config.tracks,
                                                request->options.channels);
            if (!warnings.isEmpty()) {
                request->external = warnings;
                result.getDynamicObject()->setProperty("externalMidiWarnings", warnings);
                request->info.content += ". External MIDI will not be heard in this file.";
            }
        }
        result.getDynamicObject()->setProperty("approvalSeconds", static_cast<int>(std::chrono::seconds(approval_window).count()));
        if (!request->info.editors.empty()) result.getDynamicObject()->setProperty("pendingEditors", describe_editors(request->info.editors));
        // Nobody has seen where a project without a folder goes, so the first file is always asked about.
        request->approved = grant.allow_all && !request->info.new_folder;
        file_request = std::move(request);
        file_deadline = grant_now() + approval_window;
        return reply(result);
    };
    // ADR-094: a project that was never saved gets a new folder of its own, never one that holds other files.
    const auto propose = [&](PendingFile& request, const std::string& project_name, auto name) {
        auto folder = own_folder();
        request.info.new_folder = folder.empty();
        if (folder.empty()) folder = available_folder(file_actions.projects_folder(), project_folder_name(project_name));
        request.info.path = name(folder);
    };
    using Kind = FileRequest::Kind;
    if (r.method == preset_export || r.method == preset_import) {
        if (import_request || file_request) throw LiveError{"busy", "Another confirmation is pending"};
        if (running_preset || state.preset_work.busy()) throw LiveError{"busy", "Another preset file is being read or written"};
        auto request = std::make_unique<PendingFile>();
        const bool importing = r.method == preset_import;
        request->info = {platform::LocalPipe::random_id(), grant.client.label, grant.client.pid,
                         importing ? Kind::preset_import : Kind::preset_export, 0, {}, {}};
        request->owner = owner;
        if (importing) {
            const auto& asked = r.import_files.front();
            if (!valid_name(asked.name) || asked.name.size() > max_preset_name_bytes) throw Error(ErrorCode::invalid, "Invalid preset name");
            request->provider = &preset_file_provider(state.devices, r.device_filter);
            request->file = std::make_shared<LocalMediaFile>(open_preset_file(*request->provider,
                std::filesystem::path(std::u8string(asked.path.begin(), asked.path.end()))));
            request->info.path = request->file->path();
            request->name = asked.name;
        } else {
            const auto preset = state.presets.info(r.preset);
            request->provider = &preset_file_provider(state.devices, preset.type);
            request->preset = r.preset;
            request->name = preset.name;
            const auto name = output_file_name(r.name_arg, request->provider->preset_files->extension);
            propose(*request, state.display_name(), [&](const auto& folder) { return available_output(folder, name); });
        }
        request->info.content = "\"" + request->name + "\" for " + std::string(request->provider->name);
        return ask(std::move(request));
    }

    if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
    const bool saves = r.method == project_save || r.method == project_save_as;
    if (saves) state.require_synchronized(); // An export asks the musician instead (#245).
    if (r.method == project_save) {
        if (state.save_as_required())
            throw LiveError{"destination_required", "This project has no writable file of its own. Use project.save-as"};
        file_actions.save(state.path, false);
        return reply(file_receipt("completed", {}, state.path, r.base));
    }
    if (import_request || file_request) throw LiveError{"busy", "Another confirmation is pending"};
    auto request = std::make_unique<PendingFile>();
    request->info = {platform::LocalPipe::random_id(), grant.client.label, grant.client.pid,
                     r.method == project_save_as ? Kind::save : r.method == export_tracks ? Kind::tracks : r.method == export_versions ? Kind::versions : Kind::wave, 0, {}, {}};
    request->owner = owner;
    request->base = r.base;
    if (r.method != project_save_as) {
        request->info.editors = state.pending_editors();
        if (file_actions.exporting()) refuse_export(owner);
        request->project = state.view.project;
        request->config = r.render_config;
        request->options = r.track_options;
        request->versions = r.versions;
        request->config.domain = &transport.domain();
        const auto extent = playback_extent(*request->project);
        if (extent.value == 0) throw LiveError{"empty", "The project has nothing to export"};
        const auto rate = request->config.sample_rate;
        if (rate < render_min_rate || rate > render_max_rate) throw Error(ErrorCode::invalid, "Unsupported sample rate");
        validate_wave_options(request->options.wave, true, rate);
        auto& range = request->config.range;
        if (r.section) range = section_range(*request->project, *r.section);
        if (range) {
            if (range->start.value < 0 || range->end <= range->start) throw Error(ErrorCode::invalid, "Invalid export range");
            require_render_extent(*range, *request->project);
        }
        const auto bar_at = [&](Tick tick) { return "bar " + std::to_string(state.meter().position(tick).bar); };
        const char* file_type_label = request->options.wave.format == AudioFileFormat::flac ? "FLAC" :
                                      request->options.wave.format == AudioFileFormat::ogg ? "OGG Vorbis" :
                                      request->options.wave.format == AudioFileFormat::mp3 ? "MP3" : "WAV";
        request->info.content = (r.section ? "Section \"" + *r.section + "\"" : range ? std::string("Part of the arrangement")
                                                                                     : std::string("Whole arrangement")) +
            (range ? ", from " + bar_at(range->start) + " to " + bar_at({range->end.value - 1}) : "") +
            ", stereo " + file_type_label + " at " + std::to_string(rate) + " Hz, " + describe_wave_options(request->options.wave);
        if (r.method == export_tracks) {
            const auto plan = plan_track_export(*request->project, request->options);
            request->info.files = plan.files.size();
            request->info.content = describe_track_export(plan, request->options) + ". " + request->info.content;
        }
        if (r.method == export_versions) {
            const auto chosen = chosen_versions(*request->project, request->versions);
            // What the musician approves stays the same if the suggestion changes later.
            request->versions.clear();
            std::string names;
            for (const auto& version : chosen) {
                request->versions.push_back(version.variant);
                names += (names.empty() ? "" : ", ") + version.name;
            }
            request->info.files = chosen.size();
            request->info.content = std::to_string(chosen.size()) + (chosen.size() == 1 ? " file: " : " files: ") + names + ". " + request->info.content;
        }
    }
    if (request->info.folder()) {
        const auto name = output_file_name(r.name_arg, "");
        propose(*request, state.display_name(), [&](const auto& folder) { return available_folder(folder, name); });
        // Refuses a reserved name before the musician is asked. The check needs a folder that exists.
        if (!request->info.new_folder) AtomicFolder::target(request->info.path);
    } else {
        const bool saving = r.method == project_save_as;
        const auto name = output_file_name(r.name_arg, saving ? ".kj" : audio_file_extension(request->options.wave.format));
        propose(*request, saving ? name.substr(0, name.rfind('.')) : state.display_name(),
                [&](const auto& folder) { return available_output(folder, name); });
    }
    return ask(std::move(request));
}

juce::var LiveSession::dispatch_bounce(Request& r, Grant& grant) {
    const auto reply = [&r](var result) { return success(r.id, std::move(result)); };
    const auto& owner = grant.client.ticket;
    using State = AudioRenderTask::State;
    const auto describe = [](const Bounce& job) {
        const auto& task = *job.task;
        constexpr std::array states{"running", "completed", "cancelled", "failed"};
        auto result = object({{"jobId", juce::String(job.id)}, {"kind", "bounce"}, {"state", states[static_cast<std::size_t>(task.state)]},
            {"baseRevision", number(job.base)}, {"channelId", number(task.placement.channel)}, {"name", utf8(task.placement.name)}});
        auto& out = *result.getDynamicObject();
        if (task.placement.keep) out.setProperty("keptVariant", number(task.placement.keep->value));
        if (task.state == State::running) {
            out.setProperty("completedFrames", number(task.completed.load(std::memory_order_relaxed)));
            out.setProperty("totalFrames", number(task.total.load(std::memory_order_relaxed)));
        }
        if (task.state == State::failed)
            out.setProperty("error", object({{"code", juce::String(task.error_code)}, {"message", utf8(task.error)}}));
        if (task.state != State::completed) return result;
        out.setProperty("revision", number(task.revision));
        out.setProperty("assetId", number(task.asset.value));
        out.setProperty("trackId", task.track ? number(task.track) : var{});
        out.setProperty("regionId", task.region ? number(task.region) : var{});
        out.setProperty("originalMuted", task.placement.mute_original);
        out.setProperty("startTick", tick_value(task.audio.ticks.start));
        out.setProperty("endTick", tick_value(task.audio.ticks.end));
        const auto* samples = task.media.bytes >= task.media.frames * task.media.channels * 4 ? "float32" : "pcm24";
        out.setProperty("format", object({{"sampleRateHz", int(task.media.rate)}, {"channels", int(task.media.channels)}, {"samples", samples}}));
        out.setProperty("frameCount", number(task.media.frames));
        out.setProperty("tailFrames", number(task.audio.tail_frames));
        out.setProperty("tailTruncated", task.audio.tail_truncated);
        out.setProperty("peakDbfs", std::round(2000 * std::log10(task.audio.peak)) / 100);
        out.setProperty("digest", juce::String(task.media.digest));
        return result;
    };
    if (r.method == bounce_submit) {
        if (!(grant.scopes & project_write))
            throw missing_scope("project.write", grant.scopes, "Rendering into the project also requires project.write");
        if (r.id == grant.last_audio && r.raw == grant.audio_request && !grant.audio_response.isVoid()) return grant.audio_response;
        if (r.id <= grant.last_audio) throw LiveError{"duplicate_request", "Audio submission ID was already used"};
        grant.audio_request = r.raw;
        grant.audio_response = var{};
        grant.last_audio = r.id;
        try {
            state.require_synchronized();
            if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
            if (r.section) r.bounce.range = section_range(*state.view.project, *r.section);
            auto task = file_actions.render_audio(state.view.project, r.bounce, r.placement);
            if (!task) refuse_export(owner);
            else {
                bounces.push_back({platform::LocalPipe::random_id(), owner, r.base, std::move(task)});
                if (bounces.size() > 16) bounces.pop_front();
                auto accepted = describe(bounces.back());
                const auto external = midi_warnings(*state.view.project);
                if (!external.isEmpty()) accepted.getDynamicObject()->setProperty("externalMidiWarnings", external);
                grant.audio_response = reply(accepted);
            }
        } catch (const LiveError& error) {
            grant.audio_response = failure(r.id, error.code, error.message.c_str(), error.reason, error.details);
        } catch (const Error& error) {
            grant.audio_response = refusal(r, error);
        }
        return grant.audio_response;
    }
    if (r.method == bounce_list) {
        juce::Array<var> jobs;
        for (const auto& job : bounces) if (same_ticket(job.owner, owner)) jobs.add(describe(job));
        return reply(object({{"jobs", jobs}}));
    }
    const auto job = std::ranges::find_if(bounces, [&](const Bounce& each) { return each.id == r.audio_id && same_ticket(each.owner, owner); });
    if (job == bounces.end()) throw Error(ErrorCode::missing, "Unknown audio job");
    if (r.method == bounce_cancel) job->task->stop.request_stop();
    return reply(describe(*job));
}

juce::var LiveSession::dispatch_audio(Request& r, Grant& grant) {
    if (r.method >= bounce_submit) return dispatch_bounce(r, grant);
    const auto reply = [&r](var result) { return success(r.id, std::move(result)); };
    if (r.method == analysis_phase_latest) {
        auto result = object({});
        if (state.shared_phase && state.shared_phase->result) {
            std::ostringstream text;
            write_phase_result(text, *state.shared_phase->result);
            result.getDynamicObject()->setProperty("phase", juce::JSON::parse(juce::String::fromUTF8(text.str().c_str())));
            result.getDynamicObject()->setProperty("startedBy", juce::String(state.shared_phase->startedBy));
            result.getDynamicObject()->setProperty("agent", state.shared_phase->agent);
            result.getDynamicObject()->setProperty("startedAtUnixMs", number(static_cast<std::uint64_t>(state.shared_phase->startedAtUnixMs)));
            result.getDynamicObject()->setProperty("finishedAtUnixMs", number(static_cast<std::uint64_t>(state.shared_phase->finishedAtUnixMs)));
        }
        return reply(result);
    }
    if (r.method == audio_discover)
        return reply(object({{"audioVersion", 1}, {"methods", methods_for(grant.scopes, audio_discover)},
            {"renderProfiles", render_profiles()},
            {"limits", object({{"workers", 1}, {"activeJobs", int(AudioJobs::active_limit)},
                {"entries", int(AudioJobs::entry_limit)}, {"resultSeconds", int(AudioJobs::lifetime.count() * 60)},
                {"pcmBytes", number(AudioJobs::pcm_limit)}, {"maxSeconds", int(render_max_seconds)},
                {"minSampleRateHz", int(render_min_rate)}, {"maxSampleRateHz", int(render_max_rate)},
                {"maxNoteFrames", number(render_max_note_frames)}, {"maxWaveformBins", int(max_waveform_bins)},
                {"maxListeningSegments", int(listening_max_segments)},
                {"maxTableRows", int(listening_table_max_rows)}, {"maxTableSections", int(listening_table_max_sections)},
                {"maxTableCells", int(listening_table_max_cells)}, {"maxTableSeconds", int(wave_export_max_seconds)},
                {"maxAssetSeconds", int(sample_analysis_max_seconds)}, {"maxAssetSegments", int(sample_analysis_max_segments)},
                {"maxAssetCuts", int(sample_analysis_max_cuts)}, {"maxFitCandidates", int(fit_max_candidates)}})},
            {"listening", listening_discovery()},
            {"checkpointRequires", scope_list(project_read | scope_for("history.read") | audio_render_scope)},
            {"candidateRequires", scope_list(project_read | project_write | audio_render_scope)}}));

    const auto& owner = grant.client.ticket;
    const auto kind = r.method < analysis_submit ? AudioJobKind::render : AudioJobKind::analysis;
    if (r.method == render_submit || r.method == analysis_submit || r.method == analysis_tracks ||
        r.method == analysis_asset || r.method == analysis_fit || r.method == analysis_fit_candidates ||
        r.method == analysis_phase) {
        if (r.candidate && !(grant.scopes & project_write))
            throw missing_scope("project.write", grant.scopes, "Candidate validation requires project.write");
        if ((!r.stem_tracks.empty() || r.method == analysis_tracks) && !(grant.scopes & audio_render_scope))
            throw missing_scope("audio.render", grant.scopes, "Measuring tracks also requires audio.render");
        if (r.id == grant.last_audio && r.raw == grant.audio_request && !grant.audio_response.isVoid())
            return grant.audio_response;
        if (r.id <= grant.last_audio) throw LiveError{"duplicate_request", "Audio submission ID was already used"};
        grant.audio_request = r.raw;
        grant.audio_response = var{};
        grant.last_audio = r.id;
        const auto candidate_project = [&] {
            r.resolve_names([&](std::span<const Command> commands) {
                load_offered(state, commands);
                return state.preview(commands, r.base, creation_limit);
            }, state.presets);
            load_offered(state, r.commands);
            return state.preview(r.commands, r.base, creation_limit).state.project;
        };
        try {
            juce::Array<var> external;
            AudioJobInfo admitted;
            // A committed revision does not change with an open plug-in window. The reply names what it leaves out (#245).
            const auto pending = r.method == analysis_submit ? std::vector<EditorRecord>{} : state.pending_editors();
            if (r.method == render_submit) {
                const auto& current = state.view;
                if (r.base != current.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
                audio.check_capacity();
                RenderSource source{current.project, session_id, r.base, {}};
                std::vector<Command> scripted;
                if (!r.audio_id.empty()) {
                    auto run = scripts.find(r.audio_id, owner);
                    if (run.state != script::Run::State::finished || run.mode != script::Mode::preview)
                        throw Error(ErrorCode::invalid, "Only a finished preview can be rendered");
                    if (run.base.revision != r.base) throw Error(ErrorCode::conflict, "The script ran on another revision");
                    source.project = run.report->edit.state.project;
                    source.candidate = platform::LocalPipe::random_id();
                    scripted = std::move(run.report->commands);
                }
                if (!r.checkpoint.empty()) {
                    auto project = history_writer(state)->open_version(r.checkpoint);
                    require_media(project);
                    source.checkpoint = r.checkpoint;
                    if (r.candidate) {
                        Session isolated(std::move(project), state.devices, application_media_services());
                        r.resolve_names([&](std::span<const Command> commands) { return isolated.preview(0, commands, creation_limit); }, state.presets);
                        source.project = isolated.preview(0, r.commands, creation_limit).state.project;
                        source.candidate = platform::LocalPipe::random_id();
                    } else source.project = std::make_shared<const Project>(std::move(project));
                } else if (r.candidate) {
                    source.project = candidate_project();
                    source.candidate = platform::LocalPipe::random_id();
                }
                source.project = heard_project(std::move(source.project), scripted.empty() ? r.commands : scripted);
                auto config = r.render_config;
                config.domain = &transport.domain();
                if (r.section) config.range = section_range(*source.project, *r.section);
                external = midi_warnings(*source.project, false, config.tracks);
                admitted = audio.submit_render(owner, platform::LocalPipe::random_id(), std::move(source), config);
            } else if (r.method == analysis_tracks) {
                if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
                audio.check_capacity();
                RenderSource source{state.view.project, session_id, r.base, {}};
                if (r.candidate) {
                    source.project = candidate_project();
                    source.candidate = platform::LocalPipe::random_id();
                }
                auto config = r.render_config;
                config.domain = &transport.domain();
                if (r.section) config.range = section_range(*source.project, *r.section);
                source.project = heard_project(std::move(source.project), r.commands);
                admitted = audio.submit_table(owner, platform::LocalPipe::random_id(), std::move(source), config, r.table);
            } else if (r.method == analysis_asset) {
                if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
                admitted = audio.submit_sample(owner, platform::LocalPipe::random_id(), *state.view.project,
                                              {session_id, r.base, r.asset}, r.analysis_config.range, r.phrases, r.cuts);
            } else if (r.method == analysis_fit) {
                if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
                admitted = audio.submit_fit(owner, platform::LocalPipe::random_id(), state.view.project, {session_id, r.base, {}},
                                            r.fit, &transport.domain());
            } else if (r.method == analysis_fit_candidates) {
                if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
                admitted = audio.submit_fit_candidates(owner, platform::LocalPipe::random_id(), state.view.project,
                                                       {session_id, r.base, {}}, r.fit_candidates_req, &transport.domain());
            } else if (r.method == analysis_phase) {
                if (r.base != state.view.revision) throw Error(ErrorCode::conflict, "The observed revision changed");
                auto request = r.phase_request;
                request.revision = r.base;
                if (r.phase_range_kind == "full") {
                    const auto extent = playback_extent(*state.view.project);
                    if (extent.value <= 0) throw Error(ErrorCode::invalid, "The project has no audio or music to analyze");
                    request.range = {Tick{0}, extent};
                } else if (r.phase_range_kind == "section") {
                    request.range = section_range(*state.view.project, r.phase_section);
                }
                ensure_phase_slot();
                admitted = audio.submit_phase(owner, platform::LocalPipe::random_id(), state.view.project, std::move(request));
                phase_jobs.push_back({admitted.id, owner, grant.client.label, state.view.project,
                                      juce::Time::currentTimeMillis(), true, state.generation});
            } else {
                auto listening = r.listening;
                auto config = r.analysis_config;
                if (r.section) {
                    // The section of the rendered project, in frames of that render.
                    const auto source = audio.render_project(owner, r.audio_id);
                    const auto render_info = audio.status(owner, r.audio_id, AudioJobKind::render);
                    if (!render_info.render) throw Error(ErrorCode::missing, "Render is unavailable");
                    const auto render = *render_info.render;
                    const auto ticks = section_range(*source, *r.section);
                    if (ticks.start < render.ticks.start || ticks.end > render.ticks.end)
                        throw Error(ErrorCode::invalid, "The section \"" + *r.section + "\" is outside this render");
                    const TempoIndex tempo(source->tempos, render.sample_rate);
                    config.range = FrameRange{tempo.frame(ticks.start).value - render.start_frame,
                                              std::min(tempo.frame(ticks.end).value - render.start_frame, render.frames)};
                }
                if (!r.stem_tracks.empty()) {
                    // Stems are new renders: each one is the source project as a validated candidate with only
                    // that track soloed, so it plays through its own inserts, groups and master.
                    const auto source = audio.render_project(owner, r.audio_id);
                    for (const auto track : r.stem_tracks) {
                        const auto found = std::ranges::find(source->tracks, track, &Track::id);
                        if (found == source->tracks.end()) throw Error(ErrorCode::missing, "Unknown stem track");
                        std::vector<Command> solo;
                        for (const auto& each : source->tracks)
                            if (each.mix.solo != (each.id == track)) solo.push_back(SetTrackSolo{each.id, each.id == track});
                        auto project = source;
                        if (!solo.empty()) {
                            Session isolated(Project(*source), state.devices);
                            project = isolated.preview(0, solo, creation_limit).state.project;
                        }
                        listening.stems.push_back({track.value, found->name, std::move(project)});
                    }
                }
                admitted = audio.submit_analysis(owner, platform::LocalPipe::random_id(), r.audio_id, config,
                                                 std::move(listening));
            }
            auto accepted = describe_job(admitted);
            if (!external.isEmpty()) accepted.getDynamicObject()->setProperty("externalMidiWarnings", external);
            if (!pending.empty()) accepted.getDynamicObject()->setProperty("pendingEditors", describe_editors(pending));
            grant.audio_response = reply(accepted);
        } catch (const LiveError& error) {
            grant.audio_response = failure(r.id, error.code, error.message.c_str(), error.reason, error.details);
        } catch (const RenderLimitError& error) {
            grant.audio_response = failure(r.id, code_name(error.code), error.what(), nullptr,
                limit_details(error.limit, error.actual, error.maximum, error.fits));
        } catch (const Error& error) {
            grant.audio_response = refusal(r, error);
        } catch (const AudioBusy& full) {
            const bool active = full.active >= AudioJobs::active_limit;
            const auto count = active ? full.active : full.kept, most = active ? AudioJobs::active_limit : AudioJobs::entry_limit;
            const auto message = std::to_string(count) + (active
                ? " audio jobs run or wait, at most " + std::to_string(most) + " can. Wait for one to end or cancel one, then submit again"
                : " audio jobs are kept, at most " + std::to_string(most) + " can be. Release a finished one, then submit again");
            auto details = limit_details(active ? "activeJobs" : "entries", std::to_string(count), std::to_string(most));
            auto& out = *details.getDynamicObject();
            out.setProperty("waiting", static_cast<int>(full.active ? full.active - 1 : 0)); // One job runs at a time.
            out.setProperty("retryAfterSeconds", 2);
            grant.audio_response = failure(r.id, "busy", message.c_str(), nullptr, details);
        }
        return grant.audio_response;
    }
    if (r.method == render_list || r.method == analysis_list) {
        juce::Array<var> jobs;
        for (const auto& job : audio.list(owner, kind)) jobs.add(describe_job(job));
        return reply(object({{"jobs", jobs}}));
    }
    if (r.method == render_release || r.method == analysis_release) {
        audio.release(owner, r.audio_id, kind);
        return reply(object({{"released", true}}));
    }
    if (r.method == render_cancel || r.method == analysis_cancel)
        return reply(describe_job(audio.cancel(owner, r.audio_id, kind)));
    return reply(describe_job(audio.status(owner, r.audio_id, kind),
        r.method == render_describe || r.method == analysis_result));
}

} // namespace kj::ui
