// ADR-058: MIDI controls of a source and automation of instrument parameters: model, commands, storage and sound.
#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_diff.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <functional>
#include <numbers>
#include <sstream>

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;

constexpr unsigned rate = 48'000;

struct Heard {
    std::uint64_t frame;
    unsigned number, value;
    ProcessorEventKind kind;
    bool operator==(const Heard&) const = default;
};
std::vector<Heard> heard;
std::vector<double> delivered;

// A running instrument that records the events and parameter values it receives.
class Listener final : public RetainedProcessor {
public:
    bool deliver(std::string_view id, ParameterValue value) override {
        if (id != "tone") return false;
        delivered.push_back(std::get<double>(value));
        return true;
    }
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext context, std::span<const ProcessorEvent> events, std::span<float>, std::span<float>) noexcept override {
        for (const auto& event : events) heard.push_back({context.frame + event.offset, event.pitch, event.velocity, event.kind});
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

constexpr ParameterDescriptor listener_parameters[]{
    {"tone", "Tone", "normalized", ParameterKind::continuous, 0, 1, 0, 0.5}};

const DeviceCatalog& devices() {
    static DeviceCatalog catalog = make_application_devices();
    static const bool ready = [] {
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = "test.listener";
        provider->name = "Listener";
        provider->schema = 1;
        provider->parameters = listener_parameters;
        provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Listener>(); };
        catalog.admit(provider);
        return true;
    }();
    REQUIRE(ready);
    return catalog;
}

struct Song {
    Session session{Project{"Expression", 120'000, 1, {}}, devices()};
    Snapshot state{session.snapshot()};

    // Two seconds on one track. The source has ID 1 and the clip starts at tick 0.
    explicit Song(const std::string& instrument = "kj.poly-synth", unsigned pitch = 57, std::int64_t length = 1920) {
        edit("tracks.add \"Lead\"\n");
        const auto track = id();
        edit("devices.assign-instrument " + track + " \"" + instrument + "\"\nclips.add " + track + " \"Riff\" 0 3840\n");
        edit("sources.add-note 1 0 " + std::to_string(length) + ' ' + std::to_string(pitch) + " 100\n");
    }
    std::string id() const { return std::to_string(state.project->tracks.front().id.value); }
    const Track& track() const { return state.project->tracks.front(); }
    const MidiSource& source() const { return state.project->sources.front(); }
    void edit(const std::string& records) {
        std::istringstream in("KJ-EDIT 1\n" + records);
        state = session.commit(state.revision, read_batch(in)).state;
    }
};

std::vector<float> render(const Project& project, std::uint64_t first, std::size_t frames, std::size_t block = 256) {
    const auto plan = prepare_playback(project, rate, devices());
    const auto mix = prepare_mix(project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    std::vector<float> left(frames), right(frames);
    for (std::size_t at = 0; at < frames; at += block) {
        const auto count = std::min(block, frames - at);
        REQUIRE(mix_stereo(plan, mix, first + at, std::span(left).subspan(at, count), std::span(right).subspan(at, count), *scratch));
    }
    return left;
}

double rms(std::span<const float> values) {
    double sum = 0;
    for (const auto value : values) sum += static_cast<double>(value) * value;
    return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, values.size())));
}

double difference(std::span<const float> a, std::span<const float> b) {
    double most = 0;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) most = std::max(most, std::abs(static_cast<double>(a[i]) - b[i]));
    return most;
}

// Energy of one frequency in a stretch of audio.
double tone_level(std::span<const float> values, double hertz) {
    double real = 0, imaginary = 0;
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto phase = 2 * std::numbers::pi * hertz * static_cast<double>(i) / rate;
        const auto window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(values.size()));
        real += values[i] * window * std::cos(phase);
        imaginary += values[i] * window * std::sin(phase);
    }
    return 4 * std::hypot(real, imaginary) / static_cast<double>(values.size());
}
} // namespace

TEST_CASE("Control names and ranges", "[unit]") {
    for (unsigned control = 0; control <= max_controller; ++control) CHECK(decode_control(control_name(control)) == control);
    CHECK(control_name(control_pitch_bend) == "pitch-bend");
    CHECK(control_name(control_pressure) == "pressure");
    for (const auto* bad : {"", "cc", "cc120", "cc01", "cc-1", "cc1x", "bend", "Pitch-Bend"}) CHECK_FALSE(decode_control(bad));
    CHECK(control_range(control_pitch_bend) == std::pair{-8192, 8191});
    CHECK(control_range(64) == std::pair{0, 127});
}

TEST_CASE("Source controls are edited, stored and undone", "[contract][persistence]") {
    Song song;
    const auto before = *song.state.project;
    song.edit("sources.set-control 1 \"pitch-bend\" 0:0,960:8191~30,1920:0\nsources.set-control 1 \"cc64\" 480:127\n");
    REQUIRE(song.source().controls.size() == 2);
    CHECK(song.source().controls[0].control == 64); // Ordered by number.
    CHECK(song.source().controls[1].points[1] == AutomationPoint{{960}, 8191, 30});
    song.edit("sources.replace-control-range 1 \"pitch-bend\" 900 1000 950:100\n");
    CHECK(song.source().controls[1].points == std::vector<AutomationPoint>{{{0}, 0}, {{950}, 100}, {{1920}, 0}});

    std::stringstream wire;
    write_project(wire, *song.state.project);
    CHECK(wire.str().find("control pitch-bend\npoint 0 0\npoint 950 100\n") != std::string::npos);
    CHECK(read_project(wire) == *song.state.project);

    SECTION("removal") {
        song.edit("sources.set-control 1 \"cc64\" none\nsources.replace-control-range 1 \"pitch-bend\" 0 3840 none\n");
        CHECK(song.source().controls.empty());
        CHECK_THROWS_AS(song.edit("sources.set-control 1 \"cc64\" none\n"), Error);
    }
    SECTION("undo") {
        for (int i = 0; i < 2; ++i) song.state = song.session.undo(song.state.revision);
        CHECK(*song.state.project == before);
    }
    SECTION("rejected values leave the project alone") {
        const auto kept = song.state;
        for (const auto* bad : {"sources.set-control 1 \"pitch-bend\" 0:8192\n", "sources.set-control 1 \"cc7\" 0:128\n", "sources.set-control 1 \"cc7\" 0:-1\n",
                                "sources.set-control 1 \"cc120\" 0:1\n", "sources.set-control 1 \"cc7\" 3840:1\n", "sources.set-control 1 \"cc7\" 5:1,5:2\n",
                                "sources.set-control 2 \"cc7\" 0:1\n", "sources.replace-control-range 1 \"cc7\" 0 4000 none\n",
                                "sources.set-control 1 \"cc7\" 0:-6db\n"}) {
            INFO(bad);
            CHECK_THROWS_AS(song.edit(bad), Error);
        }
        CHECK(song.session.snapshot().project == kept.project);
    }
    SECTION("a shorter source cuts its lanes, a split divides them") {
        song.edit("sources.set-control 1 \"cc1\" 0:0,3839:127\n");
        const auto whole = render(*song.state.project, 0, 4096);
        const auto clip = std::to_string(song.track().clips.front().id.value);
        song.edit("clips.split " + clip + " 1920\n");
        REQUIRE(song.state.project->sources.size() == 2);
        const auto& first = song.state.project->sources[0].controls;
        const auto& second = song.state.project->sources[1].controls;
        CHECK(first.front().points.back() == AutomationPoint{{1919}, 63});
        CHECK(second.front().points.front().at.value == 0);
        CHECK(std::abs(second.front().points.front().value - 64) <= 1);
        CHECK(difference(whole, render(*song.state.project, 0, 4096)) < 1e-6);
        // The sustain value reaches the right part, although its only point is on the left.
        CHECK(std::ranges::find(second, 64u, &ControlLane::control)->points == std::vector<AutomationPoint>{{{0}, 127}});
    }
    SECTION("differences and combination") {
        const auto diff = diff_projects(before, *song.state.project);
        const auto lanes = std::ranges::count_if(diff.changes, [](const auto& change) { return change.kind == "control"; });
        CHECK(lanes == 2);
        const auto combined = combine_projects(before, before, *song.state.project, {}, devices());
        std::ostringstream plan;
        write_combine_plan(plan, combined);
        CHECK(plan.str().find("sources.set-control") != std::string::npos);
    }
}

TEST_CASE("Pitch bend moves a note to the exact pitch", "[audio]") {
    Song bent, lower("kj.poly-synth", 55), still;
    bent.edit("sources.set-control 1 \"pitch-bend\" 0:-8192\n"); // Two semitones down.
    // The bent note is the same oscillator run slower, so it matches the lower note after the attack.
    const auto a = render(*bent.state.project, 0, 24'000), b = render(*lower.state.project, 0, 24'000);
    CHECK(rms(std::span(a).subspan(4'800)) > 0.02);
    const auto low = 440 * std::exp2((55 - 69) / 12.0);
    CHECK_THAT(tone_level(std::span(a).subspan(4'800, 14'400), low), WithinAbs(tone_level(std::span(b).subspan(4'800, 14'400), low), 1e-3));
    CHECK(difference(a, b) < 2e-3);

    SECTION("the range belongs to the instrument") {
        bent.edit("devices.set-parameter " + bent.id() + " \"bend-range\" \"i:12\"\n");
        const auto octave = render(*bent.state.project, 4'800, 14'400);
        CHECK(tone_level(octave, 110) > 10 * tone_level(octave, 220 * std::exp2(-2 / 12.0)));
    }
    SECTION("a bend starts where it is drawn") {
        bent.edit("sources.set-control 1 \"pitch-bend\" 0:0,960:0,961:-8192\n"); // Half a second in.
        const auto moved = render(*bent.state.project, 0, 48'000);
        const auto plain = render(*still.state.project, 0, 48'000);
        CHECK(difference(std::span(moved).first(23'900), std::span(plain).first(23'900)) < 1e-6);
        CHECK(tone_level(std::span(moved).subspan(26'400, 14'400), low) > 10 * tone_level(std::span(plain).subspan(26'400, 14'400), low));
    }
    SECTION("any start and any block size give the same samples") {
        bent.edit("sources.set-control 1 \"pitch-bend\" 0:0,900:8191~-40,1700:-8192\nsources.set-control 1 \"cc11\" 0:127,1900:20\n");
        const auto whole = render(*bent.state.project, 0, 60'000);
        const auto part = render(*bent.state.project, 21'337, 20'000, 64);
        CHECK(difference(std::span(whole).subspan(21'337, 20'000), part) < 1e-6);
    }
}

TEST_CASE("Volume, expression and the sustain pedal shape prepared notes", "[audio]") {
    Song plain, played("kj.poly-synth", 57);
    const auto loudness = rms(render(*plain.state.project, 4'800, 24'000));
    played.edit("sources.set-control 1 \"cc7\" 0:64\n");
    CHECK_THAT(rms(render(*played.state.project, 4'800, 24'000)) / loudness, WithinAbs(64.0 * 64 / 127 / 127, 1e-3));
    played.edit("sources.set-control 1 \"cc7\" none\nsources.set-control 1 \"cc11\" 0:0\n");
    CHECK(rms(render(*played.state.project, 4'800, 24'000)) == 0);

    Song brief("kj.poly-synth", 57, 480), held("kj.poly-synth", 57, 480); // A quarter of a second.
    held.edit("sources.set-control 1 \"cc64\" 0:127,1919:127,1920:0\n");
    CHECK(rms(render(*brief.state.project, 30'000, 9'600)) < 1e-4);
    CHECK(rms(render(*held.state.project, 30'000, 9'600)) > 0.02);
    CHECK(rms(render(*held.state.project, 60'000, 9'600)) < 1e-4); // The pedal rose after one second.
}

TEST_CASE("Tracks automate the parameters of their instrument", "[contract][audio]") {
    Song song;
    const auto t = song.id();
    SECTION("levels move while the note sounds") {
        song.edit("automation.set " + t + " 0 \"instrument:level\" 0:180000,960:180000,961:0\n");
        const auto audio = render(*song.state.project, 0, 48'000);
        Song plain;
        const auto reference = render(*plain.state.project, 0, 48'000);
        CHECK(difference(std::span(audio).first(23'900), std::span(reference).first(23'900)) < 1e-6);
        CHECK(rms(std::span(audio).subspan(26'000, 9'600)) < 1e-6);
        std::stringstream wire;
        write_project(wire, *song.state.project);
        CHECK(read_project(wire) == *song.state.project);
    }
    SECTION("a static level of zero does not silence its automation") {
        song.edit("devices.set-parameter " + t + " \"level\" \"i:0\"\nautomation.set " + t + " 0 \"instrument:level\" 0:180000\n");
        Song plain;
        CHECK(difference(render(*song.state.project, 0, 24'000), render(*plain.state.project, 0, 24'000)) < 1e-6);
    }
    SECTION("envelopes are read when a note starts") {
        song.edit("sources.add-note 1 2400 960 57 100\nautomation.set " + t + " 0 \"instrument:attack\" 0:0,2399:0,2400:500000\n");
        const auto audio = render(*song.state.project, 0, 96'000);
        CHECK(rms(std::span(audio).subspan(240, 2'400)) > 4 * rms(std::span(audio).subspan(60'240, 2'400)));
    }
    SECTION("values carry units, and unknown or fixed parameters are refused") {
        song.edit("automation.set " + t + " 0 \"instrument:attack\" 0:250ms\n");
        CHECK(song.track().automation.front().points.front().value == 250'000);
        for (const auto* bad : {" 0 \"instrument:nothing\" 0:1\n", " 0 \"instrument:waveform\" 0:1000\n", " 0 instrument:bend-range 0:1000\n",
                                " 0 \"instrument:attack\" 0:900000000\n", " 0 \"instrument:\" 0:1\n"})
            CHECK_THROWS_AS(song.edit("automation.set " + t + bad), Error);
    }
    SECTION("another instrument starts without the lanes of the last one") {
        song.edit("automation.set " + t + " 0 \"gain\" 0:-600\nautomation.set " + t + " 0 \"instrument:attack\" 0:250ms\n");
        song.edit("devices.assign-instrument " + t + " \"kj.sampler\"\n");
        REQUIRE(song.track().automation.size() == 1);
        CHECK(song.track().automation.front().parameter == "gain");
        song.state = song.session.undo(song.state.revision);
        CHECK(song.track().automation.size() == 2);
    }
}

TEST_CASE("Running instruments receive MIDI controls and parameter automation", "[audio]") {
    Song song("test.listener");
    song.edit("sources.set-control 1 \"pitch-bend\" 0:0,480:4096\nsources.set-control 1 \"cc1\" 0:10,960:10,961:90\n"
              "automation.set " + song.id() + " 0 \"instrument:tone\" 0:0,1920:1000000\n");
    const auto kinds = [&](ProcessorEventKind kind) {
        std::vector<Heard> result;
        std::ranges::copy_if(heard, std::back_inserter(result), [&](const Heard& event) { return event.kind == kind; });
        return result;
    };
    heard.clear();
    delivered.clear();
    render(*song.state.project, 0, 48'000);
    const auto bends = kinds(ProcessorEventKind::pitch_bend);
    REQUIRE(bends.size() > 20);
    CHECK((bends.front() == Heard{0, 0, 8192, ProcessorEventKind::pitch_bend}));
    CHECK(bends.back().value == 8192 + 4096);
    CHECK(bends.back().frame <= 12'000);
    CHECK(std::ranges::is_sorted(bends, {}, &Heard::value));
    const auto wheel = kinds(ProcessorEventKind::controller);
    REQUIRE(wheel.size() == 2);
    CHECK((wheel[0] == Heard{0, 1, 10, ProcessorEventKind::controller}));
    CHECK((wheel[1] == Heard{24'025, 1, 90, ProcessorEventKind::controller}));
    CHECK(kinds(ProcessorEventKind::note).size() == 1);
    REQUIRE(delivered.size() > 50);
    CHECK(std::ranges::is_sorted(delivered));
    CHECK(delivered.back() > 0.95);

    // Playback that starts in the middle first hears where the controls stand.
    heard.clear();
    render(*song.state.project, 30'000, 512);
    CHECK((std::ranges::find(heard, Heard{30'000, 0, 8192 + 4096, ProcessorEventKind::pitch_bend}) != heard.end()));
    CHECK((std::ranges::find(heard, Heard{30'000, 1, 90, ProcessorEventKind::controller}) != heard.end()));
}
