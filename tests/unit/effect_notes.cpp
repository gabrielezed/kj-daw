// ADR-087 (#209): effects that the notes of a track play.
#include <kj/api.hpp>
#include <kj/channel_render.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_plan.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <map>
#include <numbers>
#include <sstream>

using namespace kj;

namespace {
constexpr unsigned rate = 48'000;

// Sounds 1 while a note is held, whatever it hears.
struct Held final : RetainedProcessor {
    ProcessorTiming activate() override { return {}; }
    void reset() noexcept override {}
    void clear() override { held = 0; }
    void process(ProcessorContext context, std::span<const ProcessorEvent> events, std::span<float> left, std::span<float> right) noexcept override {
        auto event = events.begin();
        if (context.history) {
            held = 0;
            for (; event != events.end() && event->age; ++event) held += event->on ? 1 : -1;
        }
        for (std::size_t i = 0; i < left.size(); ++i) {
            for (; event != events.end() && event->offset <= i; ++event) held += event->on ? 1 : -1;
            left[i] = right[i] = static_cast<float>(held);
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
    int held{};
};
struct Late final : RetainedProcessor {
    ProcessorTiming activate() override { return {300, 0}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {}
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};
DeviceCatalog catalog() {
    auto devices = make_application_devices();
    const auto admit = [&](std::string_view id, bool notes, auto create) {
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = id;
        provider->name = "Test effect";
        provider->schema = 1;
        provider->note_input = notes;
        provider->create_processor = create;
        devices.admit_effect(std::move(provider));
    };
    admit("test.held", true, [](const DeviceState&, ProcessorSetup) { return std::make_unique<Held>(); });
    admit("test.late", false, [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(); });
    return devices;
}

// "Keys" has notes and no instrument. "Pad" carries the effect.
struct Song {
    explicit Song(const DeviceCatalog& catalog, bool late = false) : devices(catalog), session(Project{"Song", 120'000, 1, {}}, catalog) {
        keys = id("tracks.add \"Keys\"");
        pad = id("tracks.add \"Pad\"");
        run("devices.remove-instrument " + keys + "\nclips.add " + pad + " \"Tone\" 0 7680"); // An effect runs where sound arrives.
        run("midi.add-note " + std::to_string(project().tracks[1].clips[0].id.value) + " 0 7680 60 100");
        clip = id("clips.add " + keys + " \"Riff\" 0 7680");
        if (late) run("inserts.add " + pad + " \"test.late\" 0");
        slot = id("inserts.add " + pad + " \"test.held\" 0");
        run("inserts.set-notes " + pad + ' ' + slot + ' ' + keys);
    }
    EditResult run(const std::string& records) {
        INFO(records);
        std::istringstream input("KJ-EDIT 1\n" + records + '\n');
        return session.commit(session.snapshot().revision, read_batch(input));
    }
    std::string id(const std::string& records) { return std::to_string(run(records).created.front()); }
    void note(std::int64_t start, std::int64_t length, int pitch = 60) {
        run("midi.add-note " + clip + ' ' + std::to_string(start) + ' ' + std::to_string(length) + ' ' + std::to_string(pitch) + " 100");
        notes.emplace_back(start, start + length);
    }
    const Project& project() const { return *session.snapshot().project; }
    // 25 frames to a tick.
    int expected(std::uint64_t frame) const {
        const auto tick = static_cast<std::int64_t>(frame / 25);
        return static_cast<int>(std::ranges::count_if(notes, [&](const auto& note) { return tick >= note.first && tick < note.second; }));
    }
    const DeviceCatalog& devices;
    Session session;
    std::string keys, pad, clip, slot;
    std::vector<std::pair<std::int64_t, std::int64_t>> notes;
};

// A centered track plays 3 dB lower.
int held(float sample) { return static_cast<int>(std::lround(sample * std::numbers::sqrt2_v<float>)); }
std::vector<float> play(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t from, std::uint64_t to, std::size_t block, MixScratch& scratch) {
    std::vector<float> left(to - from), right(to - from);
    for (std::size_t done = 0; done < left.size(); done += block) {
        const auto count = std::min(block, left.size() - done);
        REQUIRE(mix_stereo(plan, mix, from + done, std::span(left).subspan(done, count), std::span(right).subspan(done, count), scratch));
    }
    return left;
}
}

TEST_CASE("Notes of a track reach an effect at their frames", "[unit][effects][notes]") {
    const auto devices = catalog();
    for (const bool late : {false, true}) {
        Song song(devices, late);
        for (int i = 0; i < 12; ++i) song.note(i * 200, i % 3 == 0 ? 500 : 100, 40 + i);
        for (const auto* change : {"", "tracks.set-mute {keys} 1", "tracks.set-solo {pad} 1"}) {
            auto record = std::string(change);
            for (const auto& [name, id] : std::map<std::string, std::string>{{"{keys}", song.keys}, {"{pad}", song.pad}})
                if (const auto found = record.find(name); found != std::string::npos) record.replace(found, name.size(), id);
            if (!record.empty()) song.run(record);
            const auto plan = prepare_playback(song.project(), rate, devices);
            const auto mix = prepare_mix(song.project(), plan, true);
            const std::uint64_t latency = late ? 300 : 0;
            for (const std::size_t block : {256u, 7u}) {
                auto scratch = std::make_unique<MixScratch>();
                for (const std::uint64_t start : {0u, 21'000u, 9'013u}) { // From the start, then two seeks.
                    const auto output = play(plan, mix, start, start + 20'000, block, *scratch);
                    std::size_t wrong = 0;
                    for (std::size_t i = latency; i < output.size(); ++i) wrong += held(output[i]) != song.expected(start + i - latency);
                    INFO(late << ' ' << change << ' ' << block << ' ' << start);
                    CHECK(wrong == 0);
                }
            }
        }
    }
}

TEST_CASE("A long arrangement brings the notes held before its recent past", "[unit][effects][notes]") {
    const auto devices = catalog();
    Song song(devices);
    song.note(0, 7'000, 30);
    std::string list;
    for (int i = 0; i < 400; ++i) {
        list += "midi.add-note " + song.clip + ' ' + std::to_string(i * 15) + " 10 " + std::to_string(40 + i % 40) + " 100\n";
        song.notes.emplace_back(i * 15, i * 15 + 10);
    }
    list.pop_back();
    song.run(list);
    const auto plan = prepare_playback(song.project(), rate, devices);
    REQUIRE(plan.note_feeds.size() == 1);
    const auto mix = prepare_mix(song.project(), plan, true);
    for (const std::uint64_t start : {100u, 20'011u, 77'777u, 149'000u, 160'000u}) {
        auto scratch = std::make_unique<MixScratch>();
        const auto output = play(plan, mix, start, start + 5'000, 256, *scratch);
        std::size_t wrong = 0;
        for (std::size_t i = 0; i < output.size(); ++i) wrong += held(output[i]) != song.expected(start + i);
        INFO(start);
        CHECK(wrong == 0);
    }
}

TEST_CASE("The render of one channel keeps the notes that play its effects", "[unit][effects][notes]") {
    const auto devices = make_application_devices();
    Session session(Project{"Song", 120'000, 1, {}}, devices);
    const auto run = [&](const std::string& records) {
        std::istringstream input("KJ-EDIT 1\n" + records + '\n');
        return session.commit(session.snapshot().revision, read_batch(input));
    };
    run("tracks.add \"Keys\"\ntracks.add \"Pad\"\ndevices.assign-instrument 2 \"kj.poly-synth\"");
    const auto riff = run("clips.add 1 \"Riff\" 0 3840").created.front(), chord = run("clips.add 2 \"Chord\" 0 3840").created.front();
    run("midi.add-note " + std::to_string(riff) + " 960 480 60 100\nmidi.add-note " + std::to_string(chord) + " 0 3840 48 100");
    const auto slot = std::to_string(run("inserts.add 2 \"kj.envelope\" 0").created.front());
    run("inserts.set-notes 2 " + slot + " 1");
    const auto audio = render_channel(*session.snapshot().project, {.channel = 2}, devices);
    const auto peak = [&](std::size_t from, std::size_t to) {
        float most = 0;
        for (auto i = from * audio.channels; i < to * audio.channels; ++i) most = std::max(most, std::abs(audio.samples.at(i)));
        return most;
    };
    CHECK(peak(0, 23'000) == 0.f);
    CHECK(peak(25'000, 34'000) > .01f);
}

TEST_CASE("Note sources are validated, saved, undone, compared, combined and planned", "[unit][effects][notes]") {
    const auto devices = catalog();
    Song song(devices);
    const auto set = [&](const std::string& slot, const std::string& source) { return "inserts.set-notes " + song.pad + ' ' + slot + ' ' + source; };
    const auto chosen = song.session.snapshot().project;
    CHECK(chosen->tracks[1].inserts[0].notes == chosen->tracks[0].id);
    std::stringstream file;
    write_project(file, *chosen);
    CHECK(file.str().find("insert " + song.slot + " \"test.held\" 0 0 1 0 0 " + song.keys + '\n') != std::string::npos);
    CHECK(read_project(file) == *chosen);
    std::istringstream empty(std::string(file.str()).replace(file.str().find(" 1 0 0 " + song.keys + '\n'), 7 + song.keys.size(), " 1 0 0"));
    CHECK_THROWS_AS(read_project(empty), Error);

    CHECK_THROWS_AS(song.run(set(song.slot, "9999")), Error);
    const auto group = song.id("groups.add \"Bus\"");
    CHECK_THROWS_AS(song.run(set(song.slot, group)), Error);
    const auto filter = song.id("inserts.add " + song.pad + " \"kj.filter\" 0");
    CHECK_THROWS_AS(song.run(set(filter, song.keys)), Error);

    song.run(set(song.slot, "0"));
    const auto own = song.session.snapshot().project;
    CHECK(own->tracks[1].inserts[0].notes == TrackId{});
    song.session.undo(song.session.snapshot().revision);
    CHECK(song.project().tracks[1].inserts[0].notes == chosen->tracks[0].id);

    const auto combined = combine_projects(*own, *own, song.project(), {}, devices);
    REQUIRE(combined.conflicts.empty());
    REQUIRE(combined.steps.size() == 1);
    CHECK(combined.steps[0].record.starts_with(set(song.slot, song.keys)));

    const auto described = plan_project(*own, R"({"tracks": [{"name": "Pad", "inserts": [{"type": "test.held", "notes": "Keys"}]}]})", devices);
    REQUIRE(described.steps.size() == 1);
    CHECK(described.steps[0].record.starts_with(set(song.slot, song.keys)));
    CHECK(plan_project(*chosen, R"({"tracks": [{"name": "Pad", "inserts": [{"type": "test.held", "notes": "Keys"}]}]})", devices).steps.empty());
    CHECK(plan_project(*chosen, R"({"tracks": [{"name": "Pad", "inserts": [{"type": "test.held", "notes": null}]}]})", devices).steps.size() == 1);

    // Removing the source returns the effect to the notes of its own track.
    song.run("tracks.remove " + song.keys);
    CHECK(song.project().tracks[0].inserts[0].notes == TrackId{});
}
