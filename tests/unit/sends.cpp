// #153 (ADR-076): several sends per track, after or before the fader.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_diff.hpp>
#include <kj/project_plan.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/production_render.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 8000;
constexpr float unit = 1e-4f; // A few steps of 16 bits.

struct Late final : RetainedProcessor {
    explicit Late(unsigned frames) : left(frames), right(frames) {}
    ProcessorTiming activate() override { return {static_cast<unsigned>(left.size()), 0}; }
    void reset() noexcept override {}
    void clear() override {
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
        at = 0;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        for (std::size_t i = 0; i < l.size(); ++i) {
            std::swap(l[i], left[at]);
            std::swap(r[i], right[at]);
            at = (at + 1) % left.size();
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
    std::vector<float> left, right;
    std::size_t at{};
};

const DeviceCatalog& devices() {
    static const auto catalog = [] {
        auto result = make_application_devices();
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = "test.late";
        provider->name = "Late";
        provider->schema = 1;
        provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(37u); };
        result.admit_effect(std::move(provider));
        return result;
    }();
    return catalog;
}

std::shared_ptr<const AudioAssetContent> impulse(std::uint32_t frames, std::uint32_t at) {
    std::string bytes = "RIFF";
    const auto number = [&](std::uint32_t v, int size) { for (int i = 0; i < size; ++i) bytes += static_cast<char>(v >> (8 * i)); };
    number(36 + frames * 2, 4);
    bytes += "WAVEfmt ";
    number(16, 4); number(1, 2); number(1, 2); number(rate, 4); number(rate * 2, 4); number(2, 2); number(16, 2);
    bytes += "data";
    number(frames * 2, 4);
    for (std::uint32_t i = 0; i < frames; ++i) number(i == at ? 8192 : 0, 2);
    const auto path = std::filesystem::current_path() / ("sends-" + std::to_string(std::random_device{}()) + ".wav");
    std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    auto content = AssetMedia::import(path);
    std::filesystem::remove(path);
    return content;
}

constexpr std::size_t hit = 50;

// One track with an impulse of 0.25 at frame 50, a reverb group and a delay group.
struct Song {
    Song() {
        const std::array<Command, 1> admit{AdmitAudioAsset{"Hit", impulse(800, hit)}};
        session.commit(0, admit);
        track = run("tracks.add \"Voice\"");
        run("tracks.set-audio " + track + " 1 0");
        reverb = run("groups.add \"Reverb\"");
        delay = run("groups.add \"Delay\"");
    }
    std::string run(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        const auto result = session.commit(session.snapshot().revision, read_batch(input));
        return result.created.empty() ? "" : std::to_string(result.created.front());
    }
    std::string send(const std::string& group, int gain, bool pre = false) {
        return run("routing.add-send " + track + ' ' + group + ' ' + std::to_string(gain) + ' ' + (pre ? "1" : "0"));
    }
    const Project& project() const { return *session.snapshot().project; }
    const std::vector<Send>& sends() const { return project().tracks.front().sends; }
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    std::string track, reverb, delay;
};

std::vector<float> render(const Project& project, std::size_t block = 64) {
    const auto prepared = prepare_production_render(project, {rate, {}, true}, devices(), true, {});
    std::vector<float> left;
    process_production_render(prepared, block, {}, [&](std::span<const std::int16_t> pcm) {
        for (std::size_t i = 0; i < pcm.size(); i += 2) left.push_back(pcm[i] / 32767.0f);
    });
    return left;
}

std::vector<float> play(const Project& project, std::size_t block = 48) {
    const auto plan = prepare_playback(project, rate, devices());
    const auto mix = prepare_mix(project, plan, true);
    const auto scratch = std::make_unique<MixScratch>();
    std::vector<float> result, left(block), right(block);
    for (std::size_t frame = 0; frame < plan.frames; frame += block) {
        mix_stereo(plan, mix, frame, left, right, *scratch);
        result.insert(result.end(), left.begin(), left.end());
    }
    result.resize(plan.frames);
    return result;
}

Project only(Project project, const std::string& group) {
    for (auto& other : project.groups) if (std::to_string(other.id.value) != group) other.gain = silent_gain;
    return project;
}

float db(int centi) { return static_cast<float>(std::pow(10, centi / 2000.0)); }
}

TEST_CASE("SEND-001 a track feeds two groups at different levels in playback and export", "[audio][routing]") {
    Song song;
    const auto dry = play(song.project())[hit];
    REQUIRE(dry > .1f);
    const auto first = song.send(song.reverb, -600), second = song.send(song.delay, -1200);
    CHECK(first != second);
    CHECK_THAT(play(song.project())[hit], WithinAbs(dry * (1 + db(-600) + db(-1200)), 1e-6));
    CHECK_THAT(render(song.project())[hit], WithinAbs(dry * (1 + db(-600) + db(-1200)), unit));
    CHECK_THAT(render(only(song.project(), song.delay))[hit], WithinAbs(dry * (1 + db(-1200)), unit));
    CHECK_THAT(render(only(song.project(), song.reverb))[hit], WithinAbs(dry * (1 + db(-600)), unit));

    song.run("routing.set-send-gain " + second + " 0");
    CHECK_THAT(render(song.project())[hit], WithinAbs(dry * (2 + db(-600)), unit));
    song.run("routing.set-send-enabled " + first + " 0");
    CHECK_THAT(render(song.project())[hit], WithinAbs(dry * 2, unit));
    song.run("routing.remove-send " + second);
    REQUIRE(song.sends().size() == 1);
    CHECK(std::to_string(song.sends().front().id.value) == first);
    CHECK_THAT(render(song.project())[hit], WithinAbs(dry, unit));
}

TEST_CASE("SEND-002 latency on one bus keeps the dry signal and both returns aligned", "[audio][routing][compensation]") {
    Song song;
    const auto dry = render(song.project())[hit];
    song.send(song.reverb, 0);
    song.send(song.delay, -600, true);
    song.run("inserts.add " + song.delay + " \"test.late\" 0");
    const auto plan = prepare_playback(song.project(), rate, devices());
    const auto mix = prepare_mix(song.project(), plan, true);
    CHECK(mix.latency == 37);
    CHECK(mix.routes[0].output_delay == 37);
    REQUIRE(mix.routes[0].sends.size() == 2);
    CHECK(mix.routes[0].sends[0].delay + mix.groups[0].output_delay == 37);
    CHECK(mix.routes[0].sends[1].delay == 0);
    for (const std::size_t block : {1, 7, 64, 256}) {
        const auto left = render(song.project(), block);
        CHECK_THAT(left[hit], WithinAbs(dry * (2 + db(-600)), unit));
        for (std::size_t i = 0; i < left.size(); ++i) if (i != hit && std::abs(left[i]) > unit) FAIL("Signal at " << i);
    }
}

TEST_CASE("SEND-003 a send before the fader ignores the fader, its automation and pan", "[audio][routing]") {
    Song song;
    const auto dry = render(song.project())[hit];
    const auto post = song.send(song.reverb, -600), pre = song.send(song.delay, -600, true);
    song.run("tracks.set-gain " + song.track + ' ' + std::to_string(silent_gain));
    CHECK_THAT(play(song.project())[hit], WithinAbs(dry * db(-600), unit));
    CHECK_THAT(render(song.project())[hit], WithinAbs(dry * db(-600), unit));
    song.run("tracks.set-gain " + song.track + " 0\nautomation.set " + song.track + " 0 \"gain\" 0:" + std::to_string(silent_gain) +
             "\ntracks.set-pan " + song.track + " 1000");
    CHECK_THAT(render(song.project())[hit], WithinAbs(dry * db(-600), unit));
    song.run("routing.set-send-pre " + pre + " 0\nrouting.set-send-pre " + post + " 1");
    CHECK_THAT(render(song.project())[hit], WithinAbs(dry * db(-600), unit));

    // Mute and the solo of another track silence it too.
    song.run("tracks.set-mute " + song.track + " 1");
    CHECK(render(song.project())[hit] == 0.0f);
    song.run("tracks.set-mute " + song.track + " 0\ntracks.add \"Other\"");
    song.run("tracks.set-solo " + std::to_string(song.project().tracks.back().id.value) + " 1");
    CHECK(render(song.project())[hit] == 0.0f);
}

TEST_CASE("SEND-004 both sides of a fader at 0 dB sound the same", "[audio][routing]") {
    for (const auto* instrument : {"", "kj.reference-sine", "kj.poly-synth"}) {
        INFO(instrument);
        Song song;
        if (*instrument)
            song.run("tracks.add \"Synth\"");
        const auto track = std::to_string(song.project().tracks.back().id.value);
        if (*instrument) {
            song.run("devices.assign-instrument " + track + " \"" + instrument + "\"");
            const auto clip = song.run("clips.add " + track + " \"Clip\" 0 960");
            song.run("midi.add-note " + clip + " 0 480 60 100");
        }
        const auto send = song.run("routing.add-send " + track + ' ' + song.reverb + " -300 0");
        const auto after = play(song.project());
        song.run("routing.set-send-pre " + send + " 1");
        const auto before = play(song.project());
        REQUIRE(after.size() == before.size());
        float peak = 0, difference = 0;
        for (std::size_t i = 0; i < after.size(); ++i) {
            peak = std::max(peak, std::abs(after[i]));
            difference = std::max(difference, std::abs(after[i] - before[i]));
        }
        CHECK(peak > .01f);
        CHECK(difference < 1e-6f);
    }
}

TEST_CASE("SEND-005 a ramp moves every send without a jump", "[audio][routing]") {
    Song song;
    const auto first = song.send(song.reverb, 0), second = song.send(song.delay, 0);
    const auto plan = prepare_playback(song.project(), rate, devices());
    const auto before = prepare_mix(song.project(), plan, true);
    song.run("routing.set-send-enabled " + first + " 0\nrouting.set-send-pre " + second + " 1");
    const auto after = prepare_mix(song.project(), plan, true);
    std::array<StereoLevel, 1> levels{track_level(before, 0)};
    std::vector<SendLevel> sends(max_sends * before.tracks.size());
    std::array<float, 2> groups{group_level(before, 0), group_level(before, 1)};
    for (std::size_t i = 0; i < 2; ++i) sends[send_index(0, i)] = send_level(before, 0, i);
    CHECK(sends[0].post == 1.0f);
    CHECK(sends[1].post == 1.0f);
    CHECK(send_level(after, 0, 0).post == 0.0f);
    CHECK(send_level(after, 0, 1).post == 0.0f);
    CHECK(send_level(after, 0, 1).pre == 1.0f);
    const auto at = [&](unsigned elapsed) {
        const auto scratch = std::make_unique<MixScratch>();
        std::array<float, 1> left{}, right{};
        MixRamp ramp{levels, master_level(before), elapsed, 100, sends, groups};
        mix_stereo(plan, after, hit, left, right, *scratch, {}, ramp);
        return left[0];
    };
    const auto dry = at(99) / 2;
    CHECK_THAT(at(49), WithinAbs(dry * 2.5f, dry * .02f));
    CHECK_THAT(at(0), WithinAbs(dry * 3, dry * .03f));
    // A preview reaches its own send only.
    CHECK(send_level(after, 0, 1, {LevelPreview::Target::send, static_cast<std::uint16_t>(send_index(0, 1)), -600}).pre == db(-600));
    CHECK(send_level(after, 0, 1, {LevelPreview::Target::send, static_cast<std::uint16_t>(send_index(0, 0)), -600}).pre == 1.0f);
}

TEST_CASE("SEND-006 sends have stable IDs, one group each and a limit", "[contract][routing]") {
    Song song;
    const auto refused = [&](const std::string& line) {
        const auto before = song.session.snapshot();
        CHECK_THROWS_AS(song.run(line), Error);
        CHECK(song.session.snapshot().project == before.project);
    };
    const auto first = song.send(song.reverb, -600), second = song.send(song.delay, -900);
    refused("routing.add-send " + song.track + ' ' + song.reverb + " 0 0");
    refused("routing.add-send " + song.track + " 9999 0 0");
    refused("routing.add-send " + song.track + " 0 0 0");
    refused("routing.set-send-destination " + first + ' ' + song.delay);
    refused("routing.set-send-gain 9999 0");
    refused("routing.set-send-gain " + first + " 99999");
    refused("groups.remove " + song.reverb);
    std::vector<std::string> groups;
    for (int i = 0; i < 7; ++i) groups.push_back(song.run("groups.add \"G" + std::to_string(i) + "\""));
    song.run("routing.set-send-destination " + first + ' ' + groups[0]);
    CHECK(std::to_string(song.sends().front().id.value) == first);
    CHECK(song.sends().front().gain == -600);
    for (int i = 1; i < 7; ++i) song.send(groups[static_cast<std::size_t>(i)], 0);
    REQUIRE(song.sends().size() == max_sends);
    refused("routing.add-send " + song.track + ' ' + song.reverb + " 0 0");
    song.run("routing.remove-send " + second);
    song.send(song.reverb, 0);
    song.run("tracks.remove " + song.track);
}

TEST_CASE("SEND-007 the one-send shortcut never drops a send", "[contract][routing]") {
    Song song;
    const auto shortcut = [&](const std::string& group, int gain) {
        song.run("routing.send " + song.track + ' ' + group + ' ' + std::to_string(gain));
    };
    shortcut(song.reverb, -600);
    REQUIRE(song.sends().size() == 1);
    const auto id = song.sends().front().id;
    shortcut(song.delay, -700);
    CHECK(song.sends() == std::vector<Send>{{id, {std::stoull(song.delay)}, -700}});
    song.send(song.reverb, 0);
    shortcut(song.reverb, -300);
    CHECK(song.sends().size() == 2);
    CHECK(song.sends().back().gain == -300);
    const auto third = song.run("groups.add \"Third\"");
    CHECK_THROWS_AS(shortcut(third, 0), Error);
    CHECK_THROWS_AS(shortcut("0", 0), Error);
    song.run("routing.remove-send " + std::to_string(id.value));
    shortcut("0", 0);
    CHECK(song.sends().empty());
}

TEST_CASE("SEND-008 undo, redo and saving keep every send", "[contract][persistence]") {
    Song song;
    song.send(song.reverb, -600);
    const auto one = song.project();
    const auto second = song.send(song.delay, -900, true);
    song.run("routing.set-send-enabled " + second + " 0");
    const auto two = song.project();
    song.session.undo(song.session.snapshot().revision);
    song.session.undo(song.session.snapshot().revision);
    CHECK(song.project().tracks == one.tracks);
    song.session.redo(song.session.snapshot().revision);
    song.session.redo(song.session.snapshot().revision);
    CHECK(song.project().tracks == two.tracks);
    std::stringstream stored;
    write_project(stored, two);
    CHECK(stored.str().find("send " + second + ' ' + song.delay + " -900 1 0\n") != std::string::npos);
    CHECK(read_project(stored) == two);
}

TEST_CASE("SEND-009 combining and describing reach every send", "[plan]") {
    Song song;
    const auto first = song.send(song.reverb, -600);
    const auto base = song.project();
    const auto edit = [&](const Project& project, const std::string& lines) {
        Session session(project, devices());
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        return *session.commit(0, read_batch(input)).state.project;
    };
    const auto combined = [&](const Project& ours, const Project& theirs) {
        const auto plan = combine_projects(base, ours, theirs, {}, devices());
        CHECK(plan.unsupported.empty());
        CHECK(plan.conflicts.empty());
        std::string batch;
        for (const auto& step : plan.steps) batch += (batch.empty() ? "" : "\n") + step.record;
        return batch.empty() ? ours : edit(ours, batch);
    };
    const auto louder = edit(base, "routing.set-send-gain " + first + " -100");
    const auto more = edit(base, "routing.add-send " + song.track + ' ' + song.delay + " -900 1\nrouting.set-send-pre " + first + " 1");
    const auto both = combined(louder, more).tracks.front().sends;
    REQUIRE(both.size() == 2);
    CHECK(both[0].gain == -100);
    CHECK(both[0].pre);
    CHECK(both[1].destination.value == std::stoull(song.delay));
    CHECK(both[1].gain == -900);
    CHECK(combined(louder, edit(base, "tracks.set-gain " + song.track + " -10")).tracks.front().sends[0].gain == -100);
    CHECK(combined(base, edit(base, "routing.remove-send " + first)).tracks.front().sends.empty());
    const auto conflict = combine_projects(base, louder, edit(base, "routing.set-send-gain " + first + " -200"), {}, devices());
    REQUIRE(conflict.conflicts.size() == 1);
    CHECK(conflict.conflicts[0].field == "gain");

    const std::string document = R"({"tracks": [{"name": "Voice", "sends": [
        {"to": "Reverb", "remove": true}, {"to": "Delay", "gain": -300, "pre": true, "enabled": false}]}]})";
    const auto described = plan_project(base, document, devices());
    const auto result = *Session(base, devices()).commit(0, plan_commands(described)).state.project;
    REQUIRE(result.tracks.front().sends.size() == 1);
    const auto& send = result.tracks.front().sends.front();
    CHECK(send.destination.value == std::stoull(song.delay));
    CHECK(send.gain == -300);
    CHECK(send.pre);
    CHECK_FALSE(send.enabled);
    CHECK(plan_project(result, R"({"tracks": [{"name": "Voice", "sends": [{"to": "Delay", "gain": -300, "pre": true, "enabled": false}]}]})",
                       devices()).steps.empty());
    CHECK_THROWS_AS(plan_project(base, R"({"tracks": [{"name": "Voice", "send": null, "sends": []}]})", devices()), Error);
}
