// API-COV-001: automated checks for the Full API Coverage invariant (owner direction of December 20, 2026).
// The first test is generic over the application catalog: every registered device parameter must publish a
// complete programmable contract and be writable and readable through the public text API. The sampler tests
// exercise the native Sampler as the reference case: construct, inspect, validate, preview, render, persist and
// restore a complete configuration through public operations only, without simulating desktop interaction.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/native/sampler.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

const DeviceCatalog& application() {
    static const DeviceCatalog catalog = make_application_devices();
    return catalog;
}

std::string quote_text(std::string_view text) {
    std::ostringstream out;
    out << std::quoted(std::string(text));
    return out.str();
}

// The JSON spelling that discovery and instrument state use for a value.
std::string json_value(const ParameterValue& value) {
    if (const auto* boolean = std::get_if<bool>(&value)) return *boolean ? "true" : "false";
    return encode_parameter(value).substr(2);
}

std::vector<Command> batch(const std::string& text) {
    std::istringstream input("KJ-EDIT 1\n" + text);
    return read_batch(input);
}

std::string set_parameter(TrackId track, std::string_view id, const ParameterValue& value) {
    return "devices.set-parameter " + std::to_string(track.value) + ' ' + quote_text(id) + ' ' +
           quote_text(encode_parameter(value)) + '\n';
}

const Track& track_named(const Project& project, std::string_view name) {
    const auto found = std::ranges::find(project.tracks, name, &Track::name);
    REQUIRE(found != project.tracks.end());
    return *found;
}

TEST_CASE("Every registered device parameter publishes a complete programmable contract", "[contract][coverage]") {
    const auto& catalog = application();
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    const auto published = discovery.str();

    for (const auto* provider : catalog.instruments()) {
        INFO("provider " << provider->id);
        CHECK(valid_device_id(provider->id));
        CHECK(provider->id.find('.') != std::string_view::npos);
        CHECK_FALSE(provider->name.empty());
        CHECK(provider->schema > 0);
        CHECK(published.find("\"id\":" + quote_text(provider->id)) != std::string::npos);
        std::set<std::string_view> ids;
        for (const auto& parameter : provider->parameters) {
            INFO("parameter " << parameter.id);
            CHECK(valid_device_id(parameter.id));
            CHECK(ids.insert(parameter.id).second);
            CHECK_FALSE(parameter.label.empty());
            CHECK(parameter.minimum <= parameter.maximum);
            CHECK_NOTHROW(validate_parameter(parameter, parameter.initial));
            if (parameter.kind == ParameterKind::boolean) {
                CHECK(parameter.minimum == 0);
                CHECK(parameter.maximum == 1);
            } else {
                CHECK(parameter.step > 0);
            }
            if (parameter.kind == ParameterKind::choice) {
                REQUIRE_FALSE(parameter.choices.empty());
                for (const auto& choice : parameter.choices) {
                    CHECK_FALSE(choice.label.empty());
                    CHECK(choice.value >= parameter.minimum);
                    CHECK(choice.value <= parameter.maximum);
                }
            } else {
                CHECK(parameter.choices.empty());
            }
            if (!parameter.binding.empty())
                CHECK(std::ranges::find(provider->audio_bindings, parameter.binding, &AudioBindingDescriptor::id) !=
                      provider->audio_bindings.end());
            // Discovery publishes identity, label, type, unit, range, resolution and default for every parameter.
            const auto row = published.find("{\"id\":" + quote_text(parameter.id) + ",\"label\":" + quote_text(parameter.label),
                                            published.find("\"id\":" + quote_text(provider->id)));
            REQUIRE(row != std::string::npos);
            const auto end = published.find("\"choices\":", row);
            const auto text = published.substr(row, end - row);
            CHECK(text.find("\"unit\":" + quote_text(parameter.unit)) != std::string::npos);
            CHECK(text.find("\"step\":") != std::string::npos);
            CHECK(text.find("\"default\":" + json_value(parameter.initial)) != std::string::npos);
            // DEVICE-001: semantics, conditions, constraints and automation capability are published.
            CHECK_FALSE(parameter.description.empty());
            CHECK(text.find("\"description\":" + quote_text(parameter.description)) != std::string::npos);
            CHECK(text.find("\"automatable\":false") != std::string::npos);
            for (const auto& condition : parameter.active_when) {
                INFO("condition on " << condition.parameter);
                CHECK(text.find("{\"parameter\":" + quote_text(condition.parameter) + ",\"values\":[") != std::string::npos);
            }
            for (const auto& constraint : parameter.constraints)
                CHECK(text.find("\"parameter\":" + quote_text(constraint.parameter) + '}') != std::string::npos);
        }
        // Published constraints are exactly the provider's own validation: defaults satisfy them and
        // breaking any one of them is rejected.
        auto defaults = catalog.defaults(provider->id);
        for (const auto& parameter : provider->parameters)
            for (const auto& constraint : parameter.constraints) {
                INFO(parameter.id << " against " << constraint.parameter);
                const auto other = *device_value(defaults, constraint.parameter);
                CHECK(satisfies(constraint.relation, *device_value(defaults, parameter.id), other));
                auto broken = defaults;
                for (auto& entry : broken.parameters)
                    if (entry.id == parameter.id) entry.value = other;
                if (constraint.relation == ParameterRelation::less || constraint.relation == ParameterRelation::greater) {
                    REQUIRE(provider->validate);
                    CHECK_THROWS_AS(provider->validate(broken), Error);
                }
            }
        CHECK(published.find("\"automation\":{\"limits\":\"Instrument parameters are not automatable yet (AUTO-001)\"}") !=
              std::string::npos);
        for (const auto& binding : provider->audio_bindings) {
            CHECK(valid_device_id(binding.id));
            CHECK_FALSE(binding.label.empty());
        }

        // Every parameter is writable through the public text API and readable through the public state query.
        Session session(Project{"Coverage", 120'000, 1, {}}, catalog);
        const auto added = session.commit(0, batch("tracks.add \"Device\"\n"));
        const TrackId track{added.created.front()};
        std::string edit = "devices.assign-instrument " + std::to_string(track.value) + ' ' + quote_text(provider->id) + '\n';
        for (const auto& parameter : provider->parameters) edit += set_parameter(track, parameter.id, parameter.initial);
        const auto committed = session.commit(1, batch(edit));
        std::ostringstream state;
        write_instrument_state(state, catalog, committed.state.project->tracks.front().instrument, false, true);
        for (const auto& parameter : provider->parameters)
            CHECK(state.str().find(quote_text(parameter.id) + ':' + json_value(parameter.initial)) != std::string::npos);
    }

    for (const auto* effect : catalog.effects()) {
        INFO("effect " << effect->id);
        CHECK(valid_device_id(effect->id));
        CHECK_FALSE(effect->name.empty());
        CHECK_FALSE(effect->control.empty());
        CHECK(effect->minimum <= effect->initial);
        CHECK(effect->initial <= effect->maximum);
        CHECK(published.find("\"id\":" + quote_text(effect->id)) != std::string::npos);
    }
}

// Discovery bounds must admit every value the command accepts, or a schema-checking client such as the MCP
// adapter cannot reach that state. Found by the MCP item workflow: take 0, ungrouping and take gain above +12 dB.
TEST_CASE("Audio item discovery bounds admit every accepted value", "[contract][coverage]") {
    std::ostringstream out;
    write_discovery(out, application(), Discovery::routing);
    const auto text = out.str();
    const auto field = [&](std::string_view operation, std::string_view name) {
        const auto at = text.find("{\"name\":\"" + std::string(operation) + "\"");
        REQUIRE(at != std::string::npos);
        const auto start = text.find("{\"name\":\"" + std::string(name) + "\"", at);
        REQUIRE(start != std::string::npos);
        return text.substr(start, text.find('}', start) - start);
    };
    CHECK(field("audio-regions.select-take", "index").find("\"minimum\":0,") != std::string::npos);
    CHECK(field("audio-regions.remove-take", "index").find("\"minimum\":0,") != std::string::npos);
    CHECK(field("audio-regions.remove-take", "others").find("\"minimum\":0,\"maximum\":1,") != std::string::npos);
    CHECK(field("audio-regions.add-take", "select").find("\"minimum\":0,\"maximum\":1,") != std::string::npos);
    CHECK(field("audio-regions.set-group", "group").find("\"minimum\":0,") != std::string::npos);
    CHECK(field("audio-regions.set-take-gain", "gain").find("\"maximum\":" + std::to_string(max_take_gain)) != std::string::npos);
    CHECK(field("audio-regions.set-properties", "gain").find("\"maximum\":" + std::to_string(max_gain)) != std::string::npos);
}

// Percentage of the source frames that selects frame `frame` exactly (ADR-035 snapping).
double position(std::uint64_t frame, std::uint64_t frames) {
    return 100.0 * static_cast<double>(frame) / static_cast<double>(frames);
}

TEST_CASE("Sampler windows address exact source frames for arbitrary lengths", "[contract][coverage][sampler]") {
    const auto& provider = native::sampler();
    const auto& catalog = application();
    for (const std::uint64_t frames : {7919ull, 480'001ull}) {
        auto data = std::make_shared<std::vector<float>>(frames);
        for (std::uint64_t i = 0; i < frames; ++i) (*data)[i] = static_cast<float>(i % 1000) / 1000.0f - 0.5f;
        const std::shared_ptr<const std::vector<float>> source = data;
        for (const auto& [first, last] : {std::pair<std::uint64_t, std::uint64_t>{1, frames - 1}, {1234, 6789},
                                          {frames / 3, frames / 3 + 1}, {0, frames}}) {
            INFO(frames << " frames, window " << first << ".." << last);
            auto state = catalog.defaults(provider.id);
            for (auto& [id, value] : state.parameters) {
                if (id == "start") value = position(first, frames);
                else if (id == "end") value = position(last, frames);
                else if (id == "level") value = 0.0;
                else if (id == "interpolation") value = std::int32_t{0};
            }
            const std::array resources{ResolvedAudioAsset{"sample", 8000, 1, *source, source}};
            const auto prepared = provider.prepare_with_audio(catalog.effective(state), 8000, resources);
            const auto note = prepared.note({8000, 60, 127, 1});
            REQUIRE(note.frames == last - first);
            std::vector<float> output(static_cast<std::size_t>(note.frames));
            note.add(0, output);
            CHECK(output.front() == (*source)[first]);
            CHECK(output.back() == (*source)[last - 1]);
        }
    }
}

struct TestDirectory {
    fs::path path = fs::current_path() / ("sampler-coverage-" + std::to_string(std::random_device{}()));
    TestDirectory() { REQUIRE(fs::create_directory(path)); }
    ~TestDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

TEST_CASE("A complete sampler configuration round trips through public operations, render, persistence and history",
          "[contract][coverage][sampler]") {
    const auto& catalog = application();
    TestDirectory dir;
    constexpr std::uint64_t frames = 7919;
    std::vector<float> samples(frames);
    for (std::uint64_t i = 0; i < frames; ++i) samples[i] = 0.5f * static_cast<float>(std::sin(0.031 * static_cast<double>(i)));
    Session session(Project{"Sampler coverage", 120'000, 1, {}}, catalog);
    const Command admit[]{AdmitAudioAsset{"Tone", AssetMedia::create(8000, 1, samples)}};
    const auto asset = session.commit(0, admit).created_assets.front();

    // Construct: a track and a phrase, then the complete instrument configuration as one atomic batch.
    const auto setup = session.commit(1, batch("tracks.add \"Sampler\"\nsources.add \"Phrase\" 3840\n"));
    const TrackId track{setup.created.front()};
    const auto source = setup.created_sources.front();
    const std::vector<std::pair<std::string_view, ParameterValue>> configuration{
        {"start", position(1234, frames)}, {"end", position(6789, frames)},
        {"fade-in", std::int32_t{2}}, {"fade-out", std::int32_t{3}}, {"reverse", true},
        {"root", std::int32_t{57}}, {"tune", std::int32_t{3}}, {"fine", std::int32_t{-25}}, {"keytrack", false},
        {"mode", std::int32_t{2}}, {"loop-start", position(2000, frames)}, {"loop-end", position(6000, frames)},
        {"crossfade", std::int32_t{5}}, {"slices", std::int32_t{4}},
        {"attack", std::int32_t{10}}, {"decay", std::int32_t{20}}, {"sustain", 50.0}, {"release", std::int32_t{40}},
        {"level", -3.0}, {"velocity", std::int32_t{50}}, {"interpolation", std::int32_t{0}},
    };
    // The reference case covers every control the provider declares.
    REQUIRE(configuration.size() == native::sampler().parameters.size());
    const auto t = std::to_string(track.value);
    const auto s = std::to_string(source.value);
    std::string edit = "devices.assign-instrument " + t + " \"kj.sampler\"\n"
                       "devices.bind-audio " + t + " \"sample\" " + std::to_string(asset.value) + '\n';
    for (const auto& [id, value] : configuration) edit += set_parameter(track, id, value);
    edit += "sources.add-note " + s + " 0 1920 57 100\n"
            "sources.add-note " + s + " 1920 960 58 64\n"
            "clips.place-source " + s + ' ' + t + " \"Phrase\" 0\n";
    const auto operations = batch(edit);

    // Preview equals commit, and candidate audio equals committed audio.
    const RenderConfig render{8000, TickRange{{0}, {3840}}, true};
    const auto before = session.snapshot();
    const auto candidate = session.preview(before.revision, operations);
    CHECK(session.snapshot().project == before.project);
    const auto committed = session.commit(before.revision, operations);
    CHECK(*candidate.state.project == *committed.state.project);
    const auto expected = render_production_signal(*committed.state.project, render, catalog).audio.stereo;
    CHECK(render_production_signal(*candidate.state.project, render, catalog).audio.stereo == expected);
    CHECK(std::ranges::any_of(expected, [](std::int16_t sample) { return sample != 0; }));

    // Inspect: the public state query reports the provider, schema, binding and every value exactly.
    const auto& instrument = track_named(*committed.state.project, "Sampler").instrument;
    CHECK(instrument.type == "kj.sampler");
    CHECK(instrument.schema == 2);
    CHECK(bound_audio_asset(instrument, "sample") == asset);
    std::ostringstream state;
    write_instrument_state(state, catalog, instrument, false, true);
    CHECK(state.str().find("\"audioBindings\":{\"sample\":\"" + std::to_string(asset.value) + "\"}") != std::string::npos);
    for (const auto& [id, value] : configuration) {
        INFO("parameter " << id);
        REQUIRE(device_value(instrument, id));
        CHECK(*device_value(instrument, id) == value);
        CHECK(state.str().find(quote_text(id) + ':' + json_value(value)) != std::string::npos);
    }

    // Validate: invalid values and cross-parameter violations fail atomically without a new revision.
    const auto revision = session.snapshot().revision;
    for (const auto* invalid : {"\"loop-start\" \"f:90\"", "\"root\" \"i:128\"", "\"root\" \"f:60\"", "\"mode\" \"i:3\"",
                                "\"cutoff\" \"f:1\"", "\"start\" \"f:100\""}) {
        INFO(invalid);
        const auto rejected = batch(set_parameter(track, "level", -12.0) + "devices.set-parameter " + t + ' ' + invalid + '\n');
        CHECK_THROWS_AS(session.preview(revision, rejected), Error);
        CHECK_THROWS_AS(session.commit(revision, rejected), Error);
        CHECK(session.snapshot().revision == revision);
        CHECK(session.snapshot().project == committed.state.project);
    }
    // DEVICE-002: provider rules apply once to each device's final state in the batch, so interdependent
    // bounds move to a disjoint window in either order. A batch whose final state breaks a rule still fails.
    const auto loop = [&](std::string_view first, std::uint64_t a, std::string_view second, std::uint64_t b) {
        const auto moved = session.preview(revision, batch(set_parameter(track, first, position(a, frames)) +
                                                          set_parameter(track, second, position(b, frames))));
        const auto& moved_instrument = track_named(*moved.state.project, "Sampler").instrument;
        CHECK(*device_value(moved_instrument, first) == ParameterValue{position(a, frames)});
        CHECK(*device_value(moved_instrument, second) == ParameterValue{position(b, frames)});
    };
    loop("loop-start", 500, "loop-end", 1500);
    loop("loop-end", 1500, "loop-start", 500);   // Narrowing first was rejected before DEVICE-002.
    loop("loop-start", 7000, "loop-end", 7500);  // Widening last was rejected before DEVICE-002.
    loop("end", 1000, "start", 100);
    const auto inverted = batch(set_parameter(track, "loop-end", position(1500, frames)) + set_parameter(track, "level", -3.0));
    CHECK_THROWS_AS(session.preview(revision, inverted), Error);
    CHECK_THROWS_AS(session.commit(revision, inverted), Error);
    // Resetting and then narrowing in the same batch is checked against the final state only.
    const auto reset = session.preview(revision, batch("devices.reset-parameters " + t + '\n' +
                                                       set_parameter(track, "end", position(10, frames)) +
                                                       set_parameter(track, "start", position(5, frames))));
    CHECK(*device_value(track_named(*reset.state.project, "Sampler").instrument, "start") == ParameterValue{position(5, frames)});
    CHECK(session.snapshot().revision == revision);

    // Persist and reopen: identical device state, binding and audio.
    const auto file = dir.path / "sampler.kj";
    save_project(file, *committed.state.project);
    const auto reopened = load_project(file);
    CHECK(track_named(reopened, "Sampler").instrument == instrument);
    REQUIRE(reopened.assets.front().availability() == AssetAvailability::available);
    CHECK(render_production_signal(reopened, render, catalog).audio.stereo == expected);

    // Restore through shared history.
    const auto undone = session.undo(revision);
    CHECK(undone.project->tracks == before.project->tracks);
    CHECK(undone.project->sources == before.project->sources);
    // Undo keeps the ID allocators, so identities are never reused; the musical state is the earlier one.
    CHECK(undone.project->pattern_placements == before.project->pattern_placements);
    const auto redone = session.redo(undone.revision);
    CHECK(*redone.project == *committed.state.project);
    CHECK(render_production_signal(*redone.project, render, catalog).audio.stereo == expected);
}

} // namespace

namespace {
using namespace kj;

PreparedInstrument silent(const DeviceState&, unsigned) {
    return {{}, [](const void*, NoteRequest) { return PreparedNote{}; }};
}

TEST_CASE("Catalogs reject parameter rules that name unusable parameters", "[contract][coverage]") {
    static constexpr ParameterChoice options[]{{0, "Off"}, {1, "On"}};
    static constexpr std::int32_t one[]{1}, two[]{2}, nine[]{9};
    static constexpr ParameterCondition on_switch[]{{"switch", one}}, on_flag_two[]{{"flag", two}},
        on_amount[]{{"amount", one}}, on_choice_nine[]{{"choice", nine}}, on_missing[]{{"missing", one}};
    static constexpr ParameterConstraint below_amount[]{{ParameterRelation::less, "amount"}},
        below_flag[]{{ParameterRelation::less, "flag"}}, below_self[]{{ParameterRelation::less, "level"}};
    const auto catalog_with = [](ParameterDescriptor rule) {
        const ParameterDescriptor fields[]{
            {"flag", "Flag", "", ParameterKind::boolean, 0, 1, 1, false},
            {"switch", "Switch", "", ParameterKind::integer, 0, 4, 1, std::int32_t{0}},
            {"choice", "Choice", "", ParameterKind::choice, 0, 1, 1, std::int32_t{0}, options},
            {"amount", "Amount", "", ParameterKind::continuous, 0, 1, 0.1, 0.5},
            rule};
        const InstrumentProvider provider{"test.rules", "Rules", 1, fields, silent};
        const InstrumentProvider* providers[]{&provider};
        return DeviceCatalog(providers, {});
    };
    const ParameterDescriptor level{"level", "Level", "", ParameterKind::continuous, 0, 1, 0.1, 0.25};
    const auto with = [&](std::span<const ParameterCondition> when, std::span<const ParameterConstraint> rules) {
        auto descriptor = level;
        descriptor.description = "A level";
        descriptor.active_when = when;
        descriptor.constraints = rules;
        return descriptor;
    };
    CHECK_NOTHROW(catalog_with(with(on_switch, below_amount)));
    CHECK_THROWS_AS(catalog_with(with(on_flag_two, {})), Error);    // Booleans compare as 0 or 1.
    CHECK_THROWS_AS(catalog_with(with(on_amount, {})), Error);      // Conditions need discrete parameters.
    CHECK_THROWS_AS(catalog_with(with(on_choice_nine, {})), Error); // Not a choice of that parameter.
    CHECK_THROWS_AS(catalog_with(with(on_missing, {})), Error);
    CHECK_THROWS_AS(catalog_with(with({}, below_flag)), Error);     // Constraints relate numeric parameters.
    CHECK_THROWS_AS(catalog_with(with({}, below_self)), Error);
    auto unnamed = with({}, {});
    unnamed.description = "\n";
    CHECK_THROWS_AS(catalog_with(unnamed), Error);
    CHECK(satisfies(ParameterRelation::less, 0.25, 0.5));
    CHECK_FALSE(satisfies(ParameterRelation::greater, std::int32_t{2}, 2.0));
    CHECK(satisfies(ParameterRelation::greater_or_equal, std::int32_t{2}, 2.0));
}

} // namespace

namespace {
using namespace kj;

class Band final : public RetainedProcessor {
public:
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {}
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

TEST_CASE("Effect rules apply once to the final state of a batch", "[contract][coverage]") {
    static constexpr ParameterConstraint below[]{{ParameterRelation::less, "high"}};
    static constexpr ParameterConstraint above[]{{ParameterRelation::greater, "low"}};
    static constexpr ParameterDescriptor band[]{
        {"low", "Low", "Hz", ParameterKind::continuous, 20, 20000, 1, 100.0, {}, {}, {}, "Lower edge", {}, below},
        {"high", "High", "Hz", ParameterKind::continuous, 20, 20000, 1, 1000.0, {}, {}, {}, "Upper edge", {}, above}};
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.band";
    provider->name = "Band";
    provider->schema = 1;
    provider->parameters = band;
    provider->validate = [](const DeviceState& state) {
        if (std::get<double>(*device_value(state, "low")) >= std::get<double>(*device_value(state, "high")))
            throw Error(ErrorCode::invalid, "Low must be below high");
    };
    provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Band>(); };
    catalog.admit_effect(provider);
    Session session(Project{"Band", 120'000, 1, {}}, catalog);
    auto state = session.commit(0, std::array<Command, 1>{AddTrack{"A"}}).state;
    const auto track = state.project->tracks[0].id.value;
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track, "test.band", 0}}).state;
    const auto slot = state.project->tracks[0].inserts[0].id;
    // Moving the band above its old upper edge sets low first, an invalid intermediate state.
    state = session.commit(state.revision, std::array<Command, 2>{SetInsertParameter{track, slot, "low", 5000.0},
                                                                  SetInsertParameter{track, slot, "high", 8000.0}}).state;
    CHECK(*device_value(state.project->tracks[0].inserts[0].state, "low") == ParameterValue{5000.0});
    const auto revision = state.revision;
    CHECK_THROWS_AS(session.commit(revision, std::array<Command, 1>{SetInsertParameter{track, slot, "high", 4000.0}}), Error);
    CHECK(session.snapshot().revision == revision);
    // An insert removed later in the batch is not checked.
    state = session.commit(revision, std::array<Command, 2>{SetInsertParameter{track, slot, "high", 4000.0},
                                                            RemoveInsert{track, slot}}).state;
    CHECK(state.project->tracks[0].inserts.empty());
}

} // namespace
