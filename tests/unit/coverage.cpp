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
            const bool follows = automatable_instrument_parameter(*provider, parameter);
            CHECK(text.find(follows ? "\"automatable\":true" : "\"automatable\":false") != std::string::npos);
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
        CHECK(published.find("\"automation\":{\"operation\":\"automation.set\",\"slot\":\"0\",\"parameter\":\"instrument:PARAMETER\"") !=
              std::string::npos);
        for (const auto& binding : provider->audio_bindings) {
            CHECK(valid_device_id(binding.id));
            CHECK_FALSE(binding.label.empty());
            const auto row = published.find("{\"id\":" + quote_text(binding.id) + ",\"label\":" + quote_text(binding.label), published.find("\"id\":" + quote_text(provider->id)));
            REQUIRE(row != std::string::npos);
            const auto text = published.substr(row, published.find('}', row) - row);
            CHECK(text.ends_with(binding.level.empty() ? "\"maxItems\":1" : "\"level\":" + quote_text(binding.level)));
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
        {"crossfade", std::int32_t{5}}, {"slices", std::int32_t{4}}, {"velocity-slices", true},
        {"attack", std::int32_t{10}}, {"decay", std::int32_t{20}}, {"sustain", 50.0}, {"release", std::int32_t{40}},
        {"level", -3.0}, {"velocity", std::int32_t{50}}, {"interpolation", std::int32_t{0}},
        {"stereo", false}, {"bend-range", std::int32_t{7}},
    };
    // The reference case covers every control the provider declares.
    REQUIRE(configuration.size() == native::sampler().parameters.size());
    const auto t = std::to_string(track.value);
    const auto s = std::to_string(source.value);
    std::string edit = "devices.assign-instrument " + t + " \"kj.sampler\"\n"
                       "devices.bind-audio " + t + " \"sample\" " + std::to_string(asset.value) + '\n';
    for (const auto& [id, value] : configuration) edit += set_parameter(track, id, value);
    edit += "devices.invoke " + t + " \"set-marker\" \"index=i:2,position=f:60\"\n";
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
    CHECK(instrument.schema == 4);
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
    const auto reset = session.preview(revision, batch("devices.invoke " + t + " \"clear-markers\" \"none\"\n" +
                                                       "devices.reset-parameters " + t + '\n' +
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

// API-010 (ADR-036): the Sampler's declared operations read the bound sample through the public query and
// write the pitch parameters through one ordinary, previewable and undoable transaction.
TEST_CASE("Sampler root detection is a provider-declared query and mutation", "[contract][coverage][sampler]") {
    const auto& catalog = application();
    constexpr unsigned rate = 8000;
    const auto tone = [](double frequency) {
        std::vector<float> samples(16000);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = 0.5f * static_cast<float>(std::sin(2 * 3.141592653589793 * frequency * static_cast<double>(i) / rate));
        return samples;
    };
    Session session(Project{"Root", 120'000, 1, {}}, catalog);
    const Command admit[]{AdmitAudioAsset{"Sharp A3", AssetMedia::create(rate, 1, tone(220 * std::exp2(20 / 1200.0)))},
                          AdmitAudioAsset{"Silence", AssetMedia::create(rate, 1, std::vector<float>(16000))}};
    const auto assets = session.commit(0, admit).created_assets;
    const auto setup = session.commit(1, batch("tracks.add \"Sampler\"\n"));
    const TrackId track{setup.created.front()};
    const auto t = std::to_string(track.value);
    auto revision = session.commit(setup.state.revision, batch("devices.assign-instrument " + t + " \"kj.sampler\"\n")).state.revision;

    // Discovery names both operations, their kinds, the results and the public entry points.
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::assets);
    const auto published = discovery.str();
    CHECK(published.find("\"name\":\"device:kj.sampler/detect-root\"") != std::string::npos);
    CHECK(published.find("\"kind\":\"query\",\"invoke\":\"devices.query\",\"readsAudio\":true") != std::string::npos);
    CHECK(published.find("\"name\":\"device:kj.sampler/match-root\"") != std::string::npos);
    CHECK(published.find("{\"id\":\"cents\",\"label\":\"Offset\"") != std::string::npos);

    // Without an available sample the operations fail as missing and change nothing.
    const auto query = [&](std::string_view operation) {
        std::ostringstream out;
        write_device_query(out, *session.snapshot().project, catalog, track.value, 0, operation, "none");
        return out.str();
    };
    CHECK_THROWS_AS(query("detect-root"), Error);
    CHECK_THROWS_AS(session.commit(revision, batch("devices.invoke " + t + " \"match-root\" \"none\"\n")), Error);
    CHECK(session.snapshot().revision == revision);

    const auto bind = [&](AudioAssetId asset) {
        revision = session.commit(revision, batch("devices.bind-audio " + t + " \"sample\" " + std::to_string(asset.value) + '\n'))
                       .state.revision;
    };
    bind(assets[1]);
    try {
        query("detect-root");
        FAIL("silence has no pitch");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::invalid);
    }
    bind(assets[0]);
    const auto found = query("detect-root");
    INFO(found);
    const std::string prefix = "{\"operation\":\"detect-root\",\"results\":{\"note\":57,\"cents\":";
    REQUIRE(found.starts_with(prefix));
    // The tone is 20 cents sharp of A3; the estimate is within a cent.
    const auto cents = std::stoi(found.substr(prefix.size()));
    CHECK(std::abs(cents - 20) <= 1);
    CHECK(found.find("\"confidence\":9") != std::string::npos);
    // A query is not a mutation, and a mutation is not a query.
    CHECK_THROWS_AS(session.preview(revision, batch("devices.invoke " + t + " \"detect-root\" \"none\"\n")), Error);
    CHECK_THROWS_AS(query("match-root"), Error);
    for (const auto* bad : {"\"match-root\" \"strength=f:1\"", "\"unknown\" \"none\"", "\"detect-root\" \"none\""}) {
        INFO(bad);
        try {
            session.preview(revision, batch("devices.invoke " + t + ' ' + bad + '\n'));
            FAIL("accepted");
        } catch (const Error& error) {
            CHECK(error.code == ErrorCode::invalid); // MCP clients see the same code.
        }
    }

    const auto before = session.snapshot();
    const auto match = batch("devices.invoke " + t + " \"match-root\" \"none\"\n");
    const auto candidate = session.preview(revision, match);
    CHECK(session.snapshot().project == before.project);
    const auto committed = session.commit(revision, match);
    CHECK(*candidate.state.project == *committed.state.project);
    const auto& instrument = track_named(*committed.state.project, "Sampler").instrument;
    CHECK(*device_value(instrument, "root") == ParameterValue{std::int32_t{57}});
    CHECK(*device_value(instrument, "fine") == ParameterValue{std::int32_t{-cents}});
    CHECK(*session.undo(committed.state.revision).project == *before.project);
}

// ADR-062: phrases, keys and hand-placed cuts reach the Sampler through declared operations.
TEST_CASE("The Sampler cuts phrases onto keys and moves a sample to a key", "[contract][coverage][sampler]") {
    const auto& catalog = application();
    constexpr unsigned rate = 16'000;
    // Two phrases of a C major melody, 20 cents sharp, with half a second between them.
    const std::vector<double> steps{0, 4, 7, 9, 7, 5, 4, 2, 0};
    std::vector<float> samples(rate * 5);
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const auto first = static_cast<std::size_t>((0.4 * static_cast<double>(i) + (i > 4 ? 0.5 : 0)) * rate);
        const auto hz = 440 * std::exp2((60.2 + steps[i] - 69) / 12);
        for (std::size_t f = 0; f < rate * 2 / 5; ++f) {
            const auto t = static_cast<double>(f) / rate, phase = 2 * 3.141592653589793 * hz * t;
            samples[first + f] = static_cast<float>(0.3 * std::min({1.0, t / 0.005, (0.4 - t) / 0.01}) * (std::sin(phase) + std::sin(2 * phase) / 2));
        }
    }
    Session session(Project{"Phrases", 120'000, 1, {}}, catalog);
    const Command admit[]{AdmitAudioAsset{"Melody", AssetMedia::create(rate, 1, std::move(samples))}};
    const auto asset = session.commit(0, admit).created_assets.front();
    const auto setup = session.commit(1, batch("tracks.add \"Sampler\"\n"));
    const TrackId track{setup.created.front()};
    const auto t = std::to_string(track.value);
    auto revision = session.commit(setup.state.revision, batch("devices.assign-instrument " + t + " \"kj.sampler\"\ndevices.bind-audio " +
                                                               t + " \"sample\" " + std::to_string(asset.value) + "\n")).state.revision;
    const auto state = [&] { return catalog.effective(track_named(*session.snapshot().project, "Sampler").instrument); };
    const auto invoke = [&](const std::string& operation, const std::string& arguments) {
        const auto edit = batch("devices.invoke " + t + " \"" + operation + "\" \"" + arguments + "\"\n");
        const auto candidate = session.preview(revision, edit);
        const auto committed = session.commit(revision, edit);
        CHECK(*candidate.state.project == *committed.state.project);
        revision = committed.state.revision;
    };
    const auto query = [&](std::string_view operation, std::string_view arguments) {
        std::ostringstream out;
        write_device_query(out, *session.snapshot().project, catalog, track.value, 0, operation, arguments);
        return out.str();
    };
    const auto original = session.snapshot().project;

    invoke("slice-phrases", "none");
    CHECK(*device_value(state(), "slices") == ParameterValue{std::int32_t{2}});
    const auto marker = query("slice-marker", "index=i:1");
    INFO(marker);
    const std::string prefix = "{\"operation\":\"slice-marker\",\"results\":{\"position\":";
    REQUIRE(marker.starts_with(prefix));
    CHECK(std::abs(std::stod(marker.substr(prefix.size())) - 50) < 0.5); // The second phrase starts at 2.5 of 5 seconds.
    CHECK_THROWS_AS(session.preview(revision, batch("devices.invoke " + t + " \"slice-phrases\" \"pause=i:600\"\n")), Error);

    // Hand edits: split, refuse a second cut in the same place, join.
    invoke("add-marker", "position=f:25");
    CHECK(*device_value(state(), "slices") == ParameterValue{std::int32_t{3}});
    CHECK_THROWS_AS(session.preview(revision, batch("devices.invoke " + t + " \"add-marker\" \"position=f:25\"\n")), Error);
    CHECK_THROWS_AS(session.preview(revision, batch("devices.invoke " + t + " \"add-marker\" \"position=f:100\"\n")), Error);
    invoke("remove-marker", "index=i:2");
    CHECK(query("slice-marker", "index=i:1").find("\"position\":25,") != std::string::npos);

    // Editors read and replace the divisions as fractions of the sample, through the same operations.
    const auto& divisions = catalog.find("kj.sampler")->divisions;
    REQUIRE(divisions);
    CHECK(divisions->read(state()) == std::vector{0.25});
    invoke("join-slices", "none");
    CHECK(divisions->read(state()).empty());
    CHECK(*session.snapshot().project == *original);
    std::vector<double> wanted;
    for (std::size_t i = 1; i <= divisions->maximum; ++i) wanted.push_back(static_cast<double>(i) / 100);
    std::vector<Command> commands{SetDeviceParameter{track, "end", 80.0, "kj.sampler"}};
    revision = session.commit(revision, commands).state.revision;
    commands.clear();
    wanted.push_back(0.9); // Outside the played region, so it is left out.
    for (const auto& step : divisions->write(state(), wanted))
        commands.push_back(InvokeDeviceOperation{track, std::string(step.operation), encode_operation_arguments(step.arguments)});
    CHECK(commands.size() == 64);
    revision = session.commit(revision, commands).state.revision;
    const auto placed = divisions->read(state());
    REQUIRE(placed.size() == 63);
    for (std::size_t i = 0; i < placed.size(); ++i) CHECK(std::abs(placed[i] - wanted[i]) < 1e-8);
    CHECK_THROWS_AS(session.preview(revision, batch("devices.invoke " + t + " \"add-marker\" \"position=f:99\"\n")), Error);
    revision = session.undo(revision).revision;

    // C major to E flat major: three semitones up and the 20 cents back.
    const auto found = query("suggest-transpose", "key=i:3,scale=i:0");
    INFO(found);
    CHECK(found.find("\"key\":0,\"scale\":0,") != std::string::npos);
    CHECK(found.find("\"semitones\":3,\"cents\":-") != std::string::npos);
    const auto before = session.snapshot().project;
    invoke("match-key", "key=i:3,scale=i:0");
    CHECK(*device_value(state(), "tune") == ParameterValue{std::int32_t{3}});
    CHECK(std::abs(std::get<std::int32_t>(*device_value(state(), "fine")) + 20) <= 4);
    invoke("match-key", "key=i:3,scale=i:0"); // Absolute, so repeating it changes nothing.
    CHECK(*device_value(state(), "tune") == ParameterValue{std::int32_t{3}});
    revision = session.undo(revision).revision;
    if (*session.snapshot().project != *before) revision = session.undo(revision).revision;
    CHECK(*session.snapshot().project == *before);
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

// API-010: processor effects declare operations through the same contract; inserts.invoke edits the slot.
TEST_CASE("Insert operations run through inserts.invoke and the insert query", "[contract][coverage]") {
    static constexpr ParameterDescriptor band[]{
        {"low", "Low", "Hz", ParameterKind::continuous, 20, 20000, 1, 100.0, {}, {}, {}, "Lower edge"},
        {"high", "High", "Hz", ParameterKind::continuous, 20, 20000, 1, 1000.0, {}, {}, {}, "Upper edge"}};
    static constexpr ParameterDescriptor ratio[]{{"ratio", "Ratio", "", ParameterKind::continuous, 1, 1000, 0.01, 1.0}};
    static constexpr DeviceOperation operations[]{
        {"octave-up", "Octave Up", "Doubles both edges", DeviceOperationKind::mutation, {}, {}, {}, false,
         [](const DeviceOperationContext& context) {
             auto state = context.state;
             for (auto& parameter : state.parameters) parameter.value = std::min(20000.0, std::get<double>(parameter.value) * 2);
             return state;
         }},
        {"ratio", "Ratio", "Reports high over low", DeviceOperationKind::query, {}, ratio, {}, false, nullptr,
         [](const DeviceOperationContext& context) {
             return std::vector<DeviceParameter>{{"ratio", std::get<double>(*device_value(context.state, "high")) /
                                                               std::get<double>(*device_value(context.state, "low"))}};
         }}};
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.band";
    provider->name = "Band";
    provider->schema = 1;
    provider->parameters = band;
    provider->operations = operations;
    provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Band>(); };
    catalog.admit_effect(provider);
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    CHECK(discovery.str().find("\"kind\":\"mutation\",\"invoke\":\"inserts.invoke\"") != std::string::npos);
    CHECK(discovery.str().find("\"kind\":\"query\",\"invoke\":\"devices.query\"") != std::string::npos);
    Session session(Project{"Band", 120'000, 1, {}}, catalog);
    auto state = session.commit(0, std::array<Command, 1>{AddTrack{"A"}}).state;
    const auto track = state.project->tracks[0].id.value;
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track, "test.band", 0}}).state;
    const auto slot = state.project->tracks[0].inserts[0].id;
    const auto before = state;
    state = session.commit(state.revision, batch("inserts.invoke " + std::to_string(track) + ' ' + std::to_string(slot.value) +
                                                 " \"octave-up\" \"none\"\n")).state;
    CHECK(*device_value(state.project->tracks[0].inserts[0].state, "high") == ParameterValue{2000.0});
    std::ostringstream out;
    write_device_query(out, *state.project, catalog, track, slot.value, "ratio", "none");
    CHECK(out.str() == "{\"operation\":\"ratio\",\"results\":{\"ratio\":10}}");
    CHECK_THROWS_AS(write_device_query(out, *state.project, catalog, track, slot.value + 1, "ratio", "none"), Error);
    CHECK(*session.undo(state.revision).project == *before.project);
}

} // namespace

TEST_CASE("Every registered instrument and effect can be described on its own", "[contract][coverage]") {
    const auto catalog = make_application_devices();
    const auto describe = [&](std::string_view type, std::string_view role, const InstrumentProvider* provider) {
        INFO(type);
        std::ostringstream out;
        write_device_description(out, catalog, type);
        const auto text = out.str();
        CHECK(text.starts_with("{\"device\":{\"id\":\"" + std::string(type) + '"'));
        CHECK(text.find("\"role\":\"" + std::string(role) + '"') != std::string::npos);
        const auto count = provider ? provider->parameters.size() : 0;
        CHECK(text.find("\"total\":" + std::to_string(count) + ",\"offset\":0,\"nextOffset\":") != std::string::npos);
        if (!provider) return;
        for (const auto& parameter : provider->parameters.first(std::min(count, device_page_limit)))
            CHECK(text.find("{\"id\":\"" + std::string(parameter.id) + '"') != std::string::npos);
    };
    for (const auto* provider : catalog.instruments()) describe(provider->id, "instrument", provider);
    for (const auto* provider : catalog.processor_effects()) describe(provider->id, "effect", provider);
    for (const auto* effect : catalog.effects()) describe(effect->id, "effect", nullptr);
}

// #187
TEST_CASE("Resetting a Sampler removes its custom cuts, and one undo brings them back", "[contract][sampler]") {
    const auto& catalog = application();
    Session session(Project{"Sampler reset", 120'000, 1, {}}, catalog);
    const std::vector<float> samples(800, 0.5f);
    const Command admit[]{AdmitAudioAsset{"Tone", AssetMedia::create(8000, 1, samples)}};
    const auto asset = std::to_string(session.commit(0, admit).created_assets.front().value);
    const auto t = std::to_string(session.commit(1, batch("tracks.add \"Sampler\"\n")).created.front());
    const auto cut = session.commit(2, batch("devices.assign-instrument " + t + " \"kj.sampler\"\n" +
                                             "devices.bind-audio " + t + " \"sample\" " + asset + '\n' +
                                             "devices.set-parameter " + t + " \"slices\" \"i:4\"\n" +
                                             "devices.invoke " + t + " \"set-marker\" \"index=i:1,position=f:35\"\n"));
    const auto before = track_named(*cut.state.project, "Sampler").instrument;
    REQUIRE(!before.opaque.empty());

    // The cuts fix the count. The error names the command and the way out.
    const auto recount = batch("tracks.add \"Other\"\ndevices.set-parameter " + t + " \"slices\" \"i:8\"\n");
    try {
        (void)session.preview(cut.state.revision, recount);
        FAIL("Expected the cuts to refuse another count");
    } catch (const Error& error) {
        const auto located = locate_error(error, recount);
        REQUIRE(located.fault);
        CHECK(located.fault->index == 1);
        CHECK(located.fault->operation == "devices.set-parameter");
        CHECK(std::string_view(located.what()).find("clear-markers") != std::string_view::npos);
    }

    const auto reset = session.commit(cut.state.revision, batch("devices.reset-parameters " + t + '\n'));
    const auto& after = track_named(*reset.state.project, "Sampler").instrument;
    CHECK(after.parameters == catalog.defaults("kj.sampler").parameters);
    CHECK(after.opaque.empty());
    CHECK(after.audio_bindings == before.audio_bindings);
    CHECK(track_named(*session.undo(reset.state.revision).project, "Sampler").instrument == before);
}
