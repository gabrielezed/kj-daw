// ADR-078 (#111): what a device shows for its values, and the value behind a text.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/display_text.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <sstream>

namespace {
using namespace kj;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

std::string fixed(double value, int digits) {
    std::ostringstream text;
    text.setf(std::ios::fixed);
    text.precision(digits);
    text << value;
    return text.str();
}
double hz(double position) { return 20 * std::pow(1000, position); }
// An equalizer frequency as many plug-ins write it: whole hertz, then kilohertz with two decimals.
std::string frequency(double position) {
    const auto value = hz(position);
    return value < 1000 ? fixed(value, 0) + " Hz" : fixed(value / 1000, 2) + " kHz";
}
double position_of(double frequency) { return std::log(frequency / 20) / std::log(1000); }

TEST_CASE("A text finds the position that shows it without help from the device", "[unit]") {
    const DisplayText eq{frequency};
    for (const auto* text : {"120 Hz", "120hz", "0.12 kHz", "+120 Hz"}) {
        const auto found = match_display_text(eq, text);
        INFO(text);
        CHECK(found.text == "120 Hz");
        CHECK_THAT(hz(found.position), WithinAbs(120, .05));
    }
    CHECK(match_display_text(eq, "2.5 kHz").text == "2.50 kHz");
    CHECK(match_display_text(eq, "20 Hz").position < .01);
    CHECK(match_display_text(eq, "20 kHz").text == "20.00 kHz");
    CHECK_THROWS_WITH(match_display_text(eq, "120"), ContainsSubstring("unit"));
    CHECK_THROWS_WITH(match_display_text(eq, "5 Hz"), ContainsSubstring("20 Hz to 20.00 kHz"));
    CHECK_THROWS_AS(match_display_text(eq, "-6 dB"), Error);
    CHECK_THROWS_AS(match_display_text(eq, "  "), Error);
}

TEST_CASE("Units can stand beside the text, fall and end at minus infinity", "[unit]") {
    const DisplayText gain{[](double at) { return at == 0 ? std::string("-inf") : fixed(-60 + at * 72, 1); }, {}, "dB"};
    CHECK_THAT(match_display_text(gain, "-6 dB").position, WithinAbs(.75, .001));
    CHECK(match_display_text(gain, "-inf dB").position == 0);
    const DisplayText falling{[](double at) { return fixed(100 - 100 * at, 0) + " %"; }};
    CHECK_THAT(match_display_text(falling, "30%").position, WithinAbs(.7, .001));
    const DisplayText time{[](double at) { return at < .5 ? fixed(at * 2000, 0) + " ms" : fixed(at * 2, 2) + " s"; }};
    CHECK_THAT(match_display_text(time, "1.5 s").position, WithinAbs(.75, .003));
    CHECK_THAT(match_display_text(time, "250 ms").position, WithinAbs(.125, .001));
}

TEST_CASE("The device's own reading counts only when its text confirms it", "[unit]") {
    // Finer than the text it shows.
    const DisplayText fine{frequency, [](const std::string& text) { return position_of(std::stod(text)); }};
    CHECK_THAT(hz(match_display_text(fine, "120.4 Hz").position), WithinAbs(120.4, 1e-6));
    // A device without a parser answers with the number itself, or nonsense.
    for (const double wrong : {1., .5, 0., 7., -1.}) {
        const DisplayText broken{frequency, [=](const std::string&) { return wrong; }};
        CHECK(match_display_text(broken, "440 Hz").text == "440 Hz");
    }
}

TEST_CASE("Words and steps match whole values", "[unit]") {
    const char* shapes[]{"Bell", "Low Shelf", "Low Cut", "Notch"};
    const DisplayText shape{[&](double at) { return std::string(shapes[std::lround(at * 3)]); }, {}, {}, 3};
    CHECK_THAT(match_display_text(shape, "low cut").position, WithinAbs(2. / 3, 1e-9));
    CHECK_THROWS_WITH(match_display_text(shape, "Comb"), ContainsSubstring("Bell, Low Shelf, Low Cut, Notch"));
    const char* rates[]{"1/4", "1/8", "1/16"};
    const DisplayText rate{[&](double at) { return std::string(rates[std::lround(at * 2)]); }, {}, {}, 2};
    CHECK(match_display_text(rate, "1/8").position == .5);
    const DisplayText voices{[](double at) { return fixed(1 + std::round(at * 31), 0); }, {}, {}, 31};
    CHECK_THAT(match_display_text(voices, "8").position, WithinAbs(7. / 31, 1e-9));
    const DisplayText wide{[](double at) { return fixed(std::round(at * 9999), 0); }, {}, {}, 9999};
    CHECK_THAT(match_display_text(wide, "1234").position, WithinAbs(1234. / 9999, 1e-9));
    // A continuous control with words: the middle of the span, not its edge.
    const DisplayText slope{[](double at) { return std::string(at < .3 ? "Off" : at < .7 ? "Soft" : "Hard"); }};
    CHECK_THAT(match_display_text(slope, "Soft").position, WithinAbs(.5, .01));
    CHECK(match_display_text(slope, "off").position == 0);
    CHECK(match_display_text(slope, "hard").position == 1);
}

struct Silent final : RetainedProcessor {
    ProcessorTiming activate() override { return {}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {}
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

TEST_CASE("Values of a hosted effect come from its inspector and name their source", "[contract][coverage]") {
    static constexpr ParameterDescriptor parameters[]{
        {"p1", "Band 1 Frequency", "normalized", ParameterKind::continuous, 0, 1, 0, .5},
        {"p2", "Band 1 Gain", "normalized", ParameterKind::continuous, 0, 1, 0, .5},
        {"p3", "Output", "normalized", ParameterKind::continuous, 0, 1, 0, .5}};
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.hosted";
    provider->name = "Hosted";
    provider->schema = 1;
    provider->parameters = parameters;
    provider->sparse_parameters = true;
    provider->initial_state = [] { return DeviceState{"test.hosted", 1, {}, {1, 2, 3}, {}}; };
    provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Silent>(); };
    catalog.admit_effect(provider);
    Session session(Project{"Values", 120'000, 1, {}}, catalog);
    auto state = session.commit(0, std::array<Command, 1>{AddTrack{"A"}}).state;
    const auto track = state.project->tracks[0].id.value;
    state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track, "test.hosted", 0}}).state;
    const auto slot = state.project->tracks[0].inserts[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SetInsertParameter{track, slot, "p1", .25}}).state;

    const auto device = find_device(*state.project, catalog, track, slot.value);
    const std::vector<ParameterDisplay> displays{{.25, "120 \"Hz\"", "1.00 kHz", "Hz"}, {.75, "+6.0", "0.0", "dB"}, {.5, "0.0", "0.0", "dB"}};
    std::ostringstream page;
    write_device_values(page, device, displays, 0, 2, "BAND 1");
    // MSVC does not accept these raw strings inside a macro.
    const std::string expected =
        R"({"deviceType":"test.hosted","hiddenSettings":true,"hiddenSettingsNote":"This plug-in also keeps settings that KJ cannot read, such as a file it loaded. )"
        R"(Read its label, or ask the musician. Do not guess.","items":[{"id":"p1","label":"Band 1 Frequency","value":0.25,"text":"120 \"Hz\"","unit":"Hz","defaultText":"1.00 kHz","source":"explicit"},)"
        R"({"id":"p2","label":"Band 1 Gain","value":0.75,"text":"+6.0","unit":"dB","defaultText":"0.0","source":"preset"}],"total":2,"offset":0,"nextOffset":null})";
    CHECK(page.str() == expected);
    std::ostringstream next;
    write_device_values(next, device, displays, 1, 1);
    CHECK_THAT(next.str(), ContainsSubstring("\"total\":3,\"offset\":1,\"nextOffset\":2"));
    CHECK_THROWS_AS(write_device_values(page, device, std::span(displays).first(2)), Error);
    CHECK_THROWS_AS(write_device_values(page, device, displays, 4), Error);
    CHECK_THROWS_AS(device_parameter_index(*device.provider, "p9"), Error);
    const ParameterMatch match{.125, "60 Hz"};
    std::ostringstream found;
    write_device_match(found, device, 0, "60 hz", &match);
    const std::string matched = R"({"parameter":"p1","value":0.125,"argument":"f:0.125","text":"60 Hz"})";
    CHECK(found.str() == matched);
    const ParameterMatch outside{1.5, "?"};
    CHECK_THROWS_AS(write_device_match(found, device, 0, "x", &outside), Error);
    CHECK_THROWS_AS(find_device(*state.project, catalog, track, slot.value + 1), Error);
}

TEST_CASE("Every native parameter reads back the text it shows", "[contract][coverage]") {
    const auto catalog = make_application_devices();
    const auto check = [](const InstrumentProvider& provider) {
        for (const auto& parameter : provider.parameters) {
            INFO(provider.id << ' ' << parameter.id);
            const auto text = parameter_text(parameter, parameter.initial);
            const auto value = parameter_from_text(parameter, text);
            CHECK(value.index() == parameter.initial.index());
            CHECK(parameter_text(parameter, value) == text);
        }
    };
    for (const auto* provider : catalog.instruments()) check(*provider);
    for (const auto* provider : catalog.processor_effects()) check(*provider);
}
} // namespace
