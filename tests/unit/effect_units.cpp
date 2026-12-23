// ADR-053 (#101): native effects in real units, explicit filter responses, EQ shelves and the conversion
// of projects saved while every control was a position from 0 to 1.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <numbers>
#include <sstream>

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;
constexpr unsigned rate = 48'000;

Snapshot edit(Session& session, const std::string& records) {
    std::istringstream input("KJ-EDIT 1\n" + records);
    return session.commit(session.snapshot().revision, read_batch(input)).state;
}

const DeviceState& first_insert(const Snapshot& state) { return state.project->tracks[0].inserts[0].state; }
double number(const DeviceState& state, std::string_view id) { return std::get<double>(*device_value(state, id)); }

// Gain in dB of a steady sine through one configured effect.
double gain_db(const DeviceCatalog& devices, const DeviceState& state, double hz) {
    auto fx = devices.processor_effect(state.type)->create_processor(state, {rate, rate, 2, true});
    fx->activate();
    std::vector<float> l(rate), r(rate);
    for (std::size_t i = 0; i < l.size(); ++i)
        l[i] = r[i] = static_cast<float>(.1 * std::sin(2 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    fx->process({}, {}, l, r);
    double sum = 0;
    for (std::size_t i = rate / 2; i < l.size(); ++i) sum += static_cast<double>(l[i]) * l[i];
    fx->deactivate();
    return 10 * std::log10(sum / (rate / 2.) / .005);
}

DeviceState configured(const DeviceCatalog& devices, std::string_view type, std::vector<DeviceParameter> values) {
    auto state = devices.effect_defaults(type);
    for (const auto& value : values)
        for (auto& entry : state.parameters) if (entry.id == value.id) entry.value = value.value;
    return devices.effective_effect(state);
}
} // namespace

TEST_CASE("Quantities resolve units, letter case and bounds against the descriptor", "[unit]") {
    constexpr ParameterDescriptor hz{"f", "F", "Hz", ParameterKind::continuous, 20, 20'000, .01, 1000.0};
    constexpr ParameterDescriptor st{"s", "S", "st", ParameterKind::integer, -48, 48, 1, std::int32_t{0}};
    constexpr ParameterDescriptor peak{"c", "C", "dBTP", ParameterKind::continuous, -20, 0, .01, -1.0};
    constexpr ParameterDescriptor ratio{"r", "R", ":1", ParameterKind::continuous, 1, 16, .01, 4.0};
    const auto resolve = [](const ParameterDescriptor& descriptor, std::string_view text) {
        const auto quantity = decode_quantity(text);
        REQUIRE(quantity);
        return resolve_quantity(descriptor, *quantity);
    };
    CHECK(std::get<double>(resolve(hz, "120hz")) == 120);
    CHECK(std::get<double>(resolve(hz, "1.5kHz")) == 1500);
    CHECK(std::get<std::int32_t>(resolve(st, "-7st")) == -7);
    CHECK(std::get<double>(resolve(peak, "-6db")) == -6);
    CHECK(std::get<double>(resolve(ratio, "4:1")) == 4);
    CHECK_THROWS_AS(resolve(hz, "10hz"), Error);
    CHECK_THROWS_AS(resolve(hz, "120ms"), Error);
    CHECK_THROWS_AS(resolve(st, "1.5st"), Error);
    for (std::string_view text : {"b:1", "i:4", "f:0.5", "0.5", "", "-", "inf", "hz", "nan"}) {
        INFO(std::string(text));
        CHECK_FALSE(decode_quantity(text));
    }
}

TEST_CASE("Scales place values by equal steps or equal ratios", "[unit]") {
    CHECK_THAT(scale_value(ParameterScale::logarithmic, 20, 20'000, 1. / 3), WithinRel(200., 1e-9));
    CHECK_THAT(scale_position(ParameterScale::logarithmic, 20, 20'000, 2'000), WithinAbs(2. / 3, 1e-9));
    CHECK(scale_value(ParameterScale::linear, -60, 0, .5) == -30);
    CHECK_THAT(scale_value(ParameterScale::quadratic, 0, 10'000, .1), WithinRel(100., 1e-9));
    CHECK_THAT(scale_position(ParameterScale::quadratic, 0, 10'000, 2'500), WithinAbs(.5, 1e-9));
    CHECK(scale_position(ParameterScale::quadratic, 0, 10'000, 0) == 0);
    for (const auto position : {-.5, 0., .3, 1., 1.5})
        CHECK_THAT(scale_position(ParameterScale::quadratic, 0, 50, scale_value(ParameterScale::quadratic, 0, 50, position)),
                   WithinAbs(position, 1e-9));
}

TEST_CASE("Clients set effects and automation in real units", "[contract][headless]") {
    const auto devices = make_application_devices();
    Session session(Project{"Units", 120'000, 1, {}}, devices);
    auto state = edit(session, "tracks.add \"A\"\ninserts.add 1 \"kj.filter\" 0\n");
    const auto slot = std::to_string(state.project->tracks[0].inserts[0].id.value);
    state = edit(session, "inserts.set-parameter 1 " + slot + " \"frequency\" \"120hz\"\n"
                           "inserts.set-parameter 1 " + slot + " \"mode\" \"i:2\"\n"
                           "automation.set 1 " + slot + " \"frequency\" 0:200hz,960:2khz,1920:500000\n"
                           "automation.set 1 0 \"gain\" 0:-6db,960:0\n");
    CHECK(number(first_insert(state), "frequency") == 120);
    CHECK(std::get<std::int32_t>(*device_value(first_insert(state), "mode")) == 2);
    const auto& lanes = state.project->tracks[0].automation;
    REQUIRE(lanes.size() == 2);
    CHECK(lanes[0].points == std::vector<AutomationPoint>{{{0}, 200'000}, {{960}, 2'000'000}, {{1920}, 500'000}});
    CHECK(lanes[1].points == std::vector<AutomationPoint>{{{0}, -600}, {{960}, 0}});
    CHECK_THROWS_AS(edit(session, "automation.set 1 " + slot + " \"frequency\" 0:5hz\n"), Error);
    CHECK_THROWS_AS(edit(session, "automation.set 1 " + slot + " \"frequency\" 0:19999\n"), Error); // Below 20 Hz.
    CHECK_THROWS_AS(edit(session, "automation.set 1 " + slot + " \"mode\" 0:0\n"), Error);
    CHECK_THROWS_AS(edit(session, "automation.set 1 0 \"pan\" 0:3db\n"), Error);

    std::ostringstream discovery;
    write_discovery(discovery, devices, Discovery::routing);
    CHECK(discovery.str().find("\"unit\":\"Hz\",\"minimum\":20,\"maximum\":20000") != std::string::npos);
    CHECK(discovery.str().find("\"scale\":\"logarithmic\"") != std::string::npos);
}

TEST_CASE("Filter responses and EQ shelves match their analytic gains", "[audio][contract]") {
    const auto devices = make_application_devices();
    // A 12 dB per octave high-pass at 120 Hz with Q 0.7071 is -3.01 dB at the cutoff and flat above.
    const auto high = configured(devices, "kj.filter", {{"frequency", 120.}, {"resonance", std::numbers::sqrt2 / 2}, {"mode", std::int32_t{2}}});
    CHECK_THAT(gain_db(devices, high, 120), WithinAbs(-3.01, .05));
    CHECK_THAT(gain_db(devices, high, 5'000), WithinAbs(0, .05));
    CHECK(gain_db(devices, high, 30) < -23);
    const auto band = configured(devices, "kj.filter", {{"frequency", 1'000.}, {"mode", std::int32_t{1}}});
    CHECK_THAT(gain_db(devices, band, 1'000), WithinAbs(0, .05));

    const auto low_shelf = configured(devices, "kj.eq", {{"frequency", 300.}, {"gain", -3.}, {"shape", std::int32_t{1}}});
    CHECK_THAT(gain_db(devices, low_shelf, 20), WithinAbs(-3, .05));
    CHECK_THAT(gain_db(devices, low_shelf, 300), WithinAbs(-1.5, .05));
    CHECK_THAT(gain_db(devices, low_shelf, 10'000), WithinAbs(0, .05));
    const auto high_shelf = configured(devices, "kj.eq", {{"frequency", 3'000.}, {"gain", 6.}, {"shape", std::int32_t{2}}});
    CHECK_THAT(gain_db(devices, high_shelf, 50), WithinAbs(0, .05));
    CHECK_THAT(gain_db(devices, high_shelf, 3'000), WithinAbs(3, .05));
    CHECK_THAT(gain_db(devices, high_shelf, 18'000), WithinAbs(6, .1));
    const auto bell = configured(devices, "kj.eq", {{"frequency", 1'000.}, {"gain", 6.}});
    CHECK_THAT(gain_db(devices, bell, 1'000), WithinAbs(6, .05));
}

TEST_CASE("Projects saved with 0 to 1 effect controls open in real units", "[persistence][contract]") {
    const auto devices = make_application_devices();
    Session source(Project{"Old", 120'000, 1, {}}, devices);
    auto state = edit(source, "tracks.add \"A\"\nclips.add 1 \"C\" 0 1920\n");
    state = edit(source, "midi.add-note " + std::to_string(state.project->tracks[0].clips[0].id.value) + " 0 1920 60 100\n");
    auto old = *state.project;
    old.next_id = 100;
    old.tracks[0].inserts = {
        {{12}, "kj.filter", 0, false, {"kj.filter", 1, {{"frequency", 1. / 3}, {"mode", .9}, {"resonance", .04}}}},
        {{13}, "kj.limiter", 0, false, {"kj.limiter", 1, {{"ceiling", .95}, {"release", .2}}}}};
    old.tracks[0].automation = {{{12}, "frequency", {{{0}, 0}, {{960}, 1'000'000}}},
                                {{12}, "mode", {{{0}, 0}, {{960}, 1'000'000}}},
                                {{13}, "ceiling", {{{0}, 950'000}}}};
    old.master_inserts = {{{14}, "kj.distortion", 0, false,
                           {"kj.distortion", 1, {{"curve", std::int32_t{1}}, {"drive", .5}, {"output", 1.}, {"tone", 0.}}}}};
    std::stringstream file;
    write_project(file, old);

    Session session(read_project(file), devices);
    const auto opened = session.snapshot();
    const auto& track = opened.project->tracks[0];
    CHECK(track.inserts[0].state.schema == 2);
    CHECK_THAT(number(track.inserts[0].state, "frequency"), WithinRel(200., 1e-9));
    CHECK(std::get<std::int32_t>(*device_value(track.inserts[0].state, "mode")) == 2);
    CHECK_THAT(number(track.inserts[1].state, "ceiling"), WithinAbs(-1, 1e-9));
    CHECK(number(opened.project->master_inserts[0].state, "drive") == 18);
    CHECK(number(opened.project->master_inserts[0].state, "tone") == 400);
    CHECK(track.automation[0].points == std::vector<AutomationPoint>{{{0}, 20'000}, {{960}, 20'000'000}});
    CHECK(track.automation[1].points == std::vector<AutomationPoint>{{{0}, 0}, {{960}, 3'000}});
    CHECK(track.automation[2].points == std::vector<AutomationPoint>{{{0}, -1'000}});

    // The converted project saves, reopens unchanged and drives the same parameter positions as the old file.
    std::stringstream saved;
    write_project(saved, *opened.project);
    CHECK(Session(read_project(saved), devices).snapshot().project->tracks[0].automation == track.automation);
    const auto position = [&](const Project& project, std::string_view parameter, std::uint64_t frame) {
        const auto plan = prepare_playback(project, rate, devices, {}, true);
        const auto mix = prepare_mix(project, plan, true);
        const auto found = std::ranges::find(mix.parameters, parameter, &ParameterAutomation::parameter);
        REQUIRE(found != mix.parameters.end());
        return found->curve.at(frame);
    };
    for (const std::uint64_t frame : {0, 4'000, 12'000, 20'000, 24'000}) {
        CAPTURE(frame);
        CHECK_THAT(position(old, "frequency", frame), WithinAbs(position(*opened.project, "frequency", frame), 1e-5));
        CHECK_THAT(position(*opened.project, "frequency", frame), WithinAbs(static_cast<double>(frame) / 24'000, 1e-5));
        CHECK_THAT(position(old, "mode", frame), WithinAbs(position(*opened.project, "mode", frame), 1e-5));
    }
}
