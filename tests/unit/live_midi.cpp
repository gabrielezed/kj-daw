#include <kj/midi_routing.hpp>
#include <kj/midi_schedule.hpp>
#include <kj/track_export.hpp>
#include <complex>
#include <numbers>
#include <kj/live_midi.hpp>
#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/live_monitor.hpp>
#include <kj/persistence.hpp>
#include <kj/project_plan.hpp>
#include <kj/session.hpp>
#include <sstream>
#include <catch2/catch_test_macros.hpp>
#include <thread>
#include <vector>

namespace {
using namespace kj;

MidiInputEvent message(std::initializer_list<std::uint8_t> bytes) {
    return parse_midi_input({bytes.begin(), bytes.size()}, 0).value();
}

TEST_CASE("MIDI input rejects malformed and system traffic before enqueue", "[unit][live-midi]") {
    CHECK_FALSE(parse_midi_input({}, 0));
    for (unsigned status = 0xf0; status <= 0xff; ++status) {
        const std::uint8_t bytes[]{static_cast<std::uint8_t>(status), 0, 0};
        CHECK_FALSE(parse_midi_input(bytes, 0));
        CHECK_FALSE(parse_midi_input({bytes, 1}, 0));
    }
    const std::uint8_t truncated[]{0x90, 60};
    const std::uint8_t invalid[]{0x80, 60, 128};
    CHECK_FALSE(parse_midi_input(truncated, 0));
    CHECK_FALSE(parse_midi_input(invalid, 0));
    CHECK(message({0xef, 127, 127}).message.velocity == 16383);
    CHECK(message({0xdf, 83}).channel == 16);
    CHECK_FALSE(message({0x90, 60, 0}).message.on);
}

TEST_CASE("Independent producers retain chords and release by source and channel", "[unit][live-midi]") {
    MidiInputQueue<> a, b;
    std::thread first([&] {
        a.push(message({0x90, 60, 99}));
        a.push(message({0x91, 64, 87}));
        a.push(message({0xb0, 64, 127}));
        a.push(message({0x80, 60, 0}));
        a.push(message({0x91, 64, 0}));
    });
    std::thread second([&] { b.push(message({0x90, 60, 70})); });
    first.join();
    second.join();
    LiveKeys left, right;
    std::uint64_t tokens{};
    std::vector<ProcessorEvent> heard;
    const auto emit = [&](ProcessorEvent event) { heard.push_back(event); };
    const auto play = [&](auto& queue, LiveKeys& keys) {
        queue.drain(10000, 48000, 128, [&] { keys.release(0, emit); },
                    [&](MidiInputEvent input) { return keys.apply(input, tokens, emit); });
    };
    play(a, left);
    play(b, right);
    REQUIRE(heard.size() == 4);
    CHECK(heard[0].velocity == 99);
    CHECK(heard[2].occurrence == heard[1].occurrence);
    CHECK_FALSE(heard[2].on);
    b.reset();
    play(b, right);
    REQUIRE(heard.size() == 9);
    CHECK(heard[4].occurrence == heard[3].occurrence);
    CHECK_FALSE(heard[4].on);
    CHECK(heard[7].velocity == 8192);
    a.push(message({0xb0, 64, 0}));
    play(a, left);
    REQUIRE(heard.size() == 10);
    CHECK(heard.back().occurrence == heard.front().occurrence);
    CHECK_FALSE(heard.back().on);
}

TEST_CASE("Overflow discards stale attacks and releases sounding notes", "[unit][live-midi]") {
    MidiInputQueue<2> queue;
    LiveKeys keys;
    unsigned starts{}, ends{};
    std::uint64_t tokens{};
    const auto emit = [&](ProcessorEvent event) {
        if (event.kind == ProcessorEventKind::note) ++(event.on ? starts : ends);
    };
    const auto drain = [&](bool space) {
        queue.drain(10000, 48000, 128, [&] { keys.release(0, emit); },
                    [&](MidiInputEvent input) { return space && keys.apply(input, tokens, emit); });
    };
    for (const bool overflow : {true, false}) {
        REQUIRE(queue.push(message({0x90, 60, 100})));
        drain(true);
        REQUIRE(queue.push(message({0x90, 61, 100})));
        REQUIRE(queue.push(message({0x90, 62, 100})));
        if (overflow) CHECK_FALSE(queue.push(message({0x80, 60, 0})));
        drain(overflow);
        CHECK(starts == ends);
    }
    CHECK(ends == 2);
}

TEST_CASE("MIDI arrival maps to a one-buffer delay within one frame", "[unit][live-midi]") {
    for (const unsigned rate : {44100u, 48000u})
        for (const unsigned frames : {128u, 512u})
            for (unsigned i = 0; i < frames; ++i) {
                const auto age = ((frames - i) * 1000000u + rate / 2) / rate;
                REQUIRE(midi_offset(20000 - age, 20000, rate, frames) == i);
            }
    CHECK(midi_offset(10001, 10000, 48000, 128) == 128);
}
}

TEST_CASE("Channel mode releases respect sustain and physically held keys", "[unit][live-midi]") {
    for (const std::uint8_t control : std::array<std::uint8_t, 3>{120, 121, 123}) {
        LiveKeys keys;
        std::uint64_t tokens{};
        std::vector<std::uint64_t> ended;
        const auto send = [&](std::initializer_list<std::uint8_t> bytes) {
            REQUIRE(keys.apply(message(bytes), tokens, [&](ProcessorEvent event) {
                if (event.kind == ProcessorEventKind::note && !event.on) ended.push_back(event.occurrence);
            }));
        };
        send({0xb0, 64, 127});
        send({0x90, 60, 127});
        send({0x90, 60, 96});
        send({0x80, 60, 0});
        CHECK(ended.empty());
        send({0xb0, control, 0});
        REQUIRE(ended.size() == (control == 121 ? 1u : 2u));
        send({0x80, 60, 0});
        REQUIRE(ended.size() == 2);
        CHECK(ended[0] == 1);
        CHECK(ended[1] == 2);
    }
}

// Shared test instrumentation in wave_synth_engine.cpp.
void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

TEST_CASE("MIDI routing is a project edit even without a connected device", "[contract][live-midi]") {
    const auto catalog = make_application_devices();
    Session session{Project{"Monitor", 120000, 1, {}}, catalog};
    const auto edit = [&](const std::string& line) {
        std::istringstream input("KJ-EDIT 1\n" + line + "\n");
        return session.commit(session.snapshot().revision, read_batch(input)).state;
    };
    const auto base = edit("tracks.add \"Keys\"");
    const auto id = std::to_string(base.project->tracks.front().id.value);
    const auto op = "tracks.set-midi-input " + id;
    CHECK_THROWS_AS(edit(op + " \"\" \"\" 17"), Error);
    CHECK_THROWS_AS(edit(op + " \"x\" \"\" 1"), Error);
    const auto routed = edit(op + " \"x\" \"y\" 16");
    CHECK(routed.project->tracks.front().midi == MidiRoute{"x", "y", 16});
    std::stringstream file;
    write_project(file, *routed.project);
    CHECK(read_project(file) == *routed.project);
    auto older = file.str();
    older.replace(older.find("KJ-PROJECT 38"), 13, "KJ-PROJECT 32");
    std::istringstream refused(older);
    CHECK_THROWS_AS(read_project(refused), Error); // Format 33 introduced the record.
    const auto plan = plan_project(*base.project, R"({"tracks":[{"name":"Keys","midiInput":"x","midiName":"y","midiChannel":16}]})", catalog);
    REQUIRE(plan.steps.size() == 1);
    const auto combined = combine_projects(*base.project, *base.project, *routed.project, {}, catalog);
    REQUIRE(combined.steps.size() == 1);
    CHECK(combined.steps.front().record == op + " \"x\" \"y\" 16");
    CHECK(*session.undo(routed.revision).project == *base.project);
}

TEST_CASE("Live input sounds on empty prepared and retained tracks through the production mixer", "[audio][live-midi]") {
    const auto catalog = make_application_devices();
    const auto scratch = std::make_unique<MixScratch>();
    for (const std::string type : {"kj.reference-sine", "kj.poly-synth", "kj.wave-synth"}) {
        CAPTURE(type);
        Session session{Project{"Monitor", 120000, 1, {}}, catalog};
        const auto initial = session.commit(0, std::array<Command,1>{AddTrack{"Keys"}}).state;
        const auto id = initial.project->tracks.front().id;
        auto version = session.commit(initial.revision, std::array<Command,1>{AssignInstrument{id, type}}).state;
        LiveMonitor monitor(*version.project, id, 48000, catalog, nullptr);
        auto bus = std::make_unique<LiveInputs>();
        MidiCapture capture(64);
        bus->capture = &capture;
        capture.advance(4800);
        const auto block = [&] {
            std::array<float, 512> l{}, r{};
            begin_allocation_count();
            capture.begin(100000, 48000, 0);
            monitor.render(*bus, 100000, *scratch, l, r);
            capture.advance(512);
            const auto allocations = end_allocation_count();
            REQUIRE(allocations == 0);
            return std::ranges::any_of(l, [](float v) { return std::abs(v) > 0.00001f; });
        };
        REQUIRE_FALSE(block());
        auto& port = bus->queues[1];
        REQUIRE(port.push(message({0x90, 60, 110})));
        REQUIRE(port.push(message({0x90, 64, 110})));
        REQUIRE(block());
        session.commit(version.revision, std::array<Command,1>{RenameTrack{id, "Lead"}});
        REQUIRE(port.push(message({0x80, 60, 0})));
        REQUIRE(port.push(message({0xb0, 64, 127})));
        REQUIRE(port.push(message({0x90, 64, 0})));
        REQUIRE(port.push(message({0xe0, 127, 127})));
        for (int i = 0; i < 50; ++i) REQUIRE(block());
        port.reset();
        for (int i = 0; i < 300; ++i) block();
        CHECK_FALSE(capture.events().empty());
        CHECK_FALSE(block());
    }
}

// #254: a third and a sixth key on the computer keyboard sound beside the first ones.
TEST_CASE("Six keys that are held together all sound", "[audio][live-midi]") {
    const auto catalog = make_application_devices();
    const auto scratch = std::make_unique<MixScratch>();
    constexpr std::array<std::uint8_t, 6> chord{48, 52, 55, 57, 59, 62};
    for (const std::string type : {"kj.poly-synth", "kj.wave-synth"}) {
        CAPTURE(type);
        Session session{Project{"Monitor", 120000, 1, {}}, catalog};
        const auto initial = session.commit(0, std::array<Command, 1>{AddTrack{"Keys"}}).state;
        const auto id = initial.project->tracks.front().id;
        const auto version = session.commit(initial.revision, std::array<Command, 1>{AssignInstrument{id, type}}).state;
        // Plays the first `count` keys and returns how strong the pitch of each key is.
        const auto strengths = [&](std::size_t count) {
            LiveMonitor monitor(*version.project, id, 48000, catalog, nullptr);
            auto bus = std::make_unique<LiveInputs>();
            for (std::size_t i = 0; i < count; ++i) REQUIRE(bus->queues[1].push(message({0x90, chord[i], 100})));
            std::vector<double> heard;
            for (int block = 0; block < 50; ++block) {
                std::array<float, 512> l{}, r{};
                monitor.render(*bus, 100000, *scratch, l, r);
                heard.insert(heard.end(), l.begin(), l.end());
            }
            std::array<double, chord.size()> result{};
            for (std::size_t i = 0; i < chord.size(); ++i) {
                const auto turn = 2 * std::numbers::pi * 440 * std::pow(2.0, (chord[i] - 69) / 12.0) / 48000;
                std::complex<double> sum{};
                for (std::size_t n = 0; n < heard.size(); ++n)
                    sum += heard[n] * (1 - std::cos(2 * std::numbers::pi * static_cast<double>(n) / static_cast<double>(heard.size()))) * std::polar(1.0, -turn * static_cast<double>(n));
                result[i] = std::abs(sum) / static_cast<double>(heard.size());
            }
            return result;
        };
        const auto all = strengths(chord.size());
        for (std::size_t i = 0; i < chord.size(); ++i) {
            CAPTURE(i);
            CHECK(all[i] > 0.001);
            CHECK(all[i] > 4 * strengths(i)[i]); // Its own pitch, and not an overtone of the keys below it.
        }
    }
}

TEST_CASE("Live capacity reserves all releases across input ports", "[unit][live-midi]") {
    auto bus = std::make_unique<LiveInputs>();
    LivePerformance live;
    for (auto& queue : bus->queues)
        for (int i = 0; i < 16; ++i) REQUIRE(queue.push(message({0x90, 55, 127})));
    const auto events = live.collect(*bus, 10000, 48000, 128);
    REQUIRE(bus->overload.load());
    CHECK_FALSE(live.held());
    CHECK(std::ranges::count(events, true, &ProcessorEvent::on) == 64);
    CHECK(std::ranges::count_if(events, [](auto e){ return !e.on && e.kind == ProcessorEventKind::note; }) == 64);
}

TEST_CASE("A port reconnects without carrying notes across a channel or input change", "[unit][live-midi]") {
    MidiReceiver receiver;
    LivePerformance live;
    auto bus = std::make_unique<LiveInputs>();
    auto& port = bus->queues[1];
    const MidiRoute route{"x", "y", 3};
    const std::uint8_t on[]{0x92, 48, 96}, other[]{0x91, 48, 96}, clock[]{0xf8};
    unsigned starts{}, ends{};
    const auto drain = [&] {
        for (auto event : live.collect(*bus, 100000, 48000, 256))
            if (event.kind == ProcessorEventKind::note) ++(event.on ? starts : ends);
    };
    receiver.route(port, route, "x", true);
    for (int i = 0; i < 500; ++i) REQUIRE(receiver.receive(port, clock, 1));
    CHECK_FALSE(receiver.active(100));
    REQUIRE(receiver.receive(port, other, 1));
    CHECK(receiver.active(100));
    drain();
    CHECK(starts == 0);
    for (unsigned reason = 0; reason < 4; ++reason) {
        receiver.route(port, route, "x", true);
        REQUIRE(receiver.receive(port, on, 1));
        drain();
        CHECK(starts == reason + 1);
        const auto stale = port.generation();
        if (!reason) receiver.disconnect(port);
        if (reason == 1) receiver.route(port, route, "x", false);
        if (reason == 2) receiver.route(port, route, "z", true);
        if (reason == 3) receiver.route(port, {"x", "y", 4}, "x", true);
        REQUIRE(port.push(message({0x92, 48, 96}), stale));
        drain();
        CHECK(starts == ends);
        CHECK_FALSE(live.held());
    }
}

TEST_CASE("Live voices enter the scheduled channel before polarity, mute and routing across wraps", "[audio][live-midi]") {
    const auto catalog = make_application_devices();
    Project song{"Play", 120000, 4, {{{1}, "Keys", {{{2}, "Rest first", {}, {1920}, {1}}}}},
                 {{{1}, "Line", {1920}, {{{3}, {{960}, {480}, 68, 96}}}}}, 2};
    const auto plan = prepare_playback(song, 48000, catalog);
    const auto normal = prepare_mix(song, plan, true);
    auto& track = song.tracks.front();
    LiveMonitor monitor(song, track.id, 48000, catalog, nullptr);
    track.mix.inverted = true;
    const auto inverted = prepare_mix(song, plan, true);
    track.mix.mute = true;
    const auto muted = prepare_mix(song, plan, true);
    auto bus = std::make_unique<LiveInputs>();
    auto scratch = std::make_unique<MixScratch>();
    REQUIRE(bus->queues[1].push(message({0x90, 60, 110})));
    for (unsigned pass = 0; pass < 3; ++pass) {
        std::array<float, 256> dry_l{}, dry_r{}, l{}, r{};
        monitor.render(*bus, 100000, *scratch, dry_l, dry_r, false, true);
        scratch->live_left = dry_l;
        scratch->live_right = dry_r;
        scratch->live_channel = 0;
        REQUIRE(mix_stereo(plan, normal, 0, l, r, *scratch));
        REQUIRE(std::ranges::any_of(l, [](float sample) { return sample != 0; }));
        const auto heard = l;
        REQUIRE(mix_stereo(plan, inverted, 0, l, r, *scratch));
        CHECK(std::ranges::equal(l, heard, [](float x, float y) { return x == -y; }));
        REQUIRE(mix_stereo(plan, muted, 0, l, r, *scratch));
        CHECK(std::ranges::all_of(l, [](float sample) { return sample == 0; }));
        scratch->live_left = {};
        scratch->live_right = {};
    }
}

TEST_CASE("External MIDI routes survive edits, merge and reload", "[contract][midi-output]") {
    const auto catalog = make_application_devices();
    Session session{Project{"Monitor", 120000, 1, {}}, catalog};
    const auto base = session.commit(0, std::array<Command, 1>{AddTrack{"Keys"}}).state;
    const auto id = base.project->tracks.front().id;
    const auto op = "tracks.set-midi-output " + std::to_string(id.value) + " \"x\" \"y\" 16 127 128 0";
    std::istringstream input("KJ-EDIT 1\n" + op + "\n");
    const auto routed = session.commit(base.revision, read_batch(input)).state;
    CHECK(routed.project->tracks.front().midi_output == MidiOutputRoute{"x", "y", 16, 127, 128, 0});
    std::stringstream file;
    write_project(file, *routed.project);
    CHECK(read_project(file) == *routed.project);
    const auto plan = plan_project(*base.project, R"({"tracks":[{"name":"Keys","midiOutput":"x","midiOutputName":"y","midiOutputChannel":16,"bankMsb":127,"program":0}]})", catalog);
    REQUIRE(plan.steps.size() == 1);
    const auto combined = combine_projects(*base.project, *base.project, *routed.project, {}, catalog);
    REQUIRE(combined.steps.size() == 1);
    CHECK(combined.steps.front().record == op);
    CHECK(*session.undo(routed.revision).project == *base.project);
}

TEST_CASE("An external-only part records, plays and warns until explicitly muted", "[audio][midi-output]") {
    const auto catalog = make_application_devices();
    Project song{"Play", 120000, 4, {{{1}, "Keys", {{{2}, "Rest first", {}, {1920}, {1}}}}},
                 {{{1}, "Line", {1920}, {{{3}, {{960}, {480}, 68, 96}}}}}, 2};
    auto& track = song.tracks.front();
    track.midi_output = {"x", "y", 1};
    REQUIRE(external_midi_warnings(song).size() == 1);
    CHECK(std::string(external_midi_warnings(song).front().reason) == "externalPartMissing");
    track.instrument = audio_only_device;
    REQUIRE(external_midi_warnings(song).size() == 1);
    CHECK(std::string(external_midi_warnings(song).front().reason) == "externalOnly");
    const auto plan = prepare_playback(song, 48000, catalog);
    REQUIRE(plan.external.size() == 1);
    REQUIRE(plan.external.front().sequence.events.size() == 2);
    CHECK(plan.external.front().sequence.events.front().frame == 24000);
    LiveMonitor monitor(song, track.id, 48000, catalog, nullptr);
    auto bus = std::make_unique<LiveInputs>();
    auto scratch = std::make_unique<MixScratch>();
    MidiCapture capture(64);
    struct Counts { unsigned attacks{}, pedal{}; } forwarded;
    bus->context = &forwarded;
    bus->forward = [](void* data, TrackId, ProcessorEvent event) noexcept {
        auto& counts = *static_cast<Counts*>(data);
        if (event.on) ++counts.attacks;
        if (event.kind == ProcessorEventKind::controller && event.pitch == 64 && event.velocity == 127)
            ++counts.pedal;
    };
    for (bool recording : {false, true}) {
        bus->capture = recording ? &capture : nullptr;
        capture.advance(4800);
        std::array<float, 512> left{}, right{};
        REQUIRE(bus->queues[1].push(message({0x90, 60, 110})));
        REQUIRE(bus->queues[1].push(message({0xb0, 64, 127})));
        REQUIRE(bus->queues[1].push(message({0x80, 60, 0})));
        REQUIRE(bus->queues[1].push(message({0xb0, 64, 0})));
        begin_allocation_count();
        capture.begin(100000, 48000, 0);
        monitor.render(*bus, 100000, *scratch, left, right, false, recording);
        capture.advance(512);
        const auto allocations = end_allocation_count();
        CHECK(allocations == 0);
        CHECK(std::ranges::all_of(left, [](float sample) { return sample == 0; }));
    }
    CHECK(forwarded.attacks == 2);
    CHECK(forwarded.pedal == 2);
    CHECK_FALSE(capture.events().empty());
    track.mix.mute = true;
    CHECK(external_midi_warnings(song).empty());
}

TEST_CASE("Scheduled MIDI chases controls and aligns deadlines across a tempo ramp", "[audio][midi-output]") {
    const std::array<TempoPoint, 3> tempo{{{{1}, {}, 120000, true}, {{2}, {1920}, 90000}, {{3}, {3840}, 135000}}};
    for (unsigned rate : {44100u, 48000u}) for (unsigned frames : {128u, 512u}) for (int offset : {-50, 25}) {
        const TempoIndex timing(tempo, rate);
        const auto attack = timing.frame({960}).value;
        const auto end = timing.frame({4800}).value;
        PlaybackPlan::ExternalPart part{};
        part.sequence.events = {{0, {0, 1, 76, 0, false, ProcessorEventKind::controller}},
                                {attack, {0, 60, 100, 1, true}}, {end, {0, 60, 0, 1, false}}};
        part.sequence.controls = {{1, {0}}};
        MidiOutbox<> port;
        const MidiOutputTarget target{&port, 0, 2, 1, 2, 3, offset};
        MidiSchedule cursor;
        MidiPresentationTime time;
        std::vector<MidiPacket> sent;
        const auto drain = [&](std::int64_t now) {
            while (port.dispatch(now, [&](auto packet) { sent.push_back(packet); })) {}
        };
        const auto due = [&](std::uint64_t at) {
            return 1000000 + std::llround(static_cast<double>(at+384) * 1000000 / rate) + offset * 1000;
        };
        bool ok = true;
        begin_allocation_count();
        for (std::uint64_t at = 0; at <= end; at += frames) {
            time.observe(1000000 + static_cast<std::uint64_t>(std::llround(static_cast<double>(at)*1000000/rate)), frames, rate);
            ok &= cursor.block(target, part, time, rate, at, frames, 0, 256, 128, end+frames, false);
        }
        const auto allocations = end_allocation_count();
        REQUIRE(ok);
        CHECK(allocations == 0);
        drain(due(attack)-2);
        CHECK(sent == std::vector<MidiPacket>{{0xb1, 0, 1}, {0xb1, 32, 2}, {0xc1, 3, 0}, {0xb1, 1, 76}});
        drain(due(attack)+2);
        REQUIRE(sent.size() == 5);
        CHECK(sent.back() == MidiPacket{0x91, 60, 100});
        drain(due(end)-2);
        CHECK(sent.size() == 5);
        drain(due(end)+2);
        CHECK(sent.back() == MidiPacket{0x81, 60, 0});
        sent.clear();
        REQUIRE(cursor.block(target, part, time, rate, attack, frames, 0, 256, 128, end+frames, true));
        drain(due(end+rate));
        REQUIRE(sent.size() >= 2);
        CHECK(sent[sent.size()-2] == MidiPacket{0xb1, 1, 76});
        CHECK(sent.back() == MidiPacket{0x91, 60, 100});
    }
}

TEST_CASE("Negative offsets read through a loop seam and reapply pressure before the attack", "[audio][midi-output]") {
    MidiOutbox<> port;
    const MidiOutputTarget target{&port, 4, 1, 128, 128, 128, -10};
    PlaybackPlan::ExternalPart part{};
    part.sequence.events = {{0, {0, 0, 50, 0, false, ProcessorEventKind::pressure}},
                            {1000, {0, 64, 80, 1, true}}, {3000, {0, 64, 0, 1, false}}};
    part.sequence.controls = {{control_pressure, {0}}};
    MidiPresentationTime time;
    MidiSchedule cursor;
    std::vector<MidiPacket> sent;
    const auto drain = [&](int now) {
        while (port.dispatch(now, [&](auto packet) { sent.push_back(packet); })) {}
    };
    for (unsigned i = 0; i < 4; ++i) {
        time.observe(1000000 + 5000*i, 240, 48000);
        REQUIRE(cursor.block(target, part, time, 48000, 1000 + 240*i, 240, 0, 0, 0, 1960, false, 960));
        drain(1000000 + 5000 * static_cast<int>(i));
    }
    const MidiPacket pressure{0xd0, 50, 0}, on{0x90, 64, 80}, off{0x80, 64, 0};
    REQUIRE(sent.size() >= 4);
    CHECK(std::count(sent.begin(), sent.end(), on) == 2);
    CHECK(std::count(sent.begin(), sent.end(), off) == 1);
    CHECK(sent[sent.size()-2] == pressure);
    CHECK(sent.back() == on);
    port.cancel(target.slot);
    drain(2000000);
    CHECK(std::count(sent.begin(), sent.end(), off) == 2);
}

TEST_CASE("Editing or undoing one held part preserves another part on its output", "[audio][midi-output]") {
    const auto catalog = make_application_devices();
    Project song{"Play", 120000, 7,
        {{{1}, "A", {{{2}, "Phrase", {}, {1920}, {1}}}, audio_only_device},
         {{4}, "B", {{{5}, "Phrase", {}, {1920}, {2}}}, audio_only_device}},
        {{{1}, "One", {1920}, {{{3}, {{0}, {1440}, 68, 96}}}},
         {{2}, "Two", {1920}, {{{6}, {{0}, {1440}, 70, 96}}}}}, 3};
    for (auto& track : song.tracks) track.midi_output = {"x", "y", 1};
    const auto original = prepare_playback(song, 48000, catalog);
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    auto table = routing.prepare(song, {{"x", {port, 0}}}, nullptr);
    std::vector<MidiPacket> sent;
    const auto block = [&](const PlaybackPlan& plan, unsigned frame) {
        begin_allocation_count();
        routing.begin(table.get(), 1000000 + (frame / 480) * 10000, 480, 48000, true);
        // Replacing a schedule can also restart the compensated audio graph.
        routing.render(plan, frame, 480, 0, 0, 0, plan.frames, true, 0, 1 + frame / 480);
        routing.finish();
        const auto allocations = end_allocation_count();
        CHECK(allocations == 0);
        while (port->dispatch(2000000, [&](auto packet) { sent.push_back(packet); })) {}
    };
    block(original, 0);
    REQUIRE(sent.size() == 2);
    song.sources[0].notes[0].data.pitch = 69;
    const auto edited = prepare_playback(song, 48000, catalog);
    block(edited, 480);
    REQUIRE(sent.size() == 3);
    CHECK(sent.back() == MidiPacket{0x80, 68, 0});
    block(original, 960);
    CHECK(sent.size() == 3);
    routing.cancel();
    block(original, 1440);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0x80, 70, 0}) == 1);
}

TEST_CASE("A warm song switch cannot replay the departing schedule into the new route", "[audio][midi-output]") {
    const auto catalog = make_application_devices();
    Project song{"Play", 120000, 4, {{{1}, "A", {{{2}, "Phrase", {}, {1920}, {1}}}, audio_only_device}},
        {{{1}, "One", {1920}, {{{3}, {{0}, {1440}, 68, 96}}}}}, 2};
    song.tracks.front().midi_output = {"x", "y", 1};
    const auto old = prepare_playback(song, 48000, catalog);
    auto port = std::make_shared<MidiOutbox<>>();
    const MidiRouting::Connections ports{{"x", {port, 0}}};
    MidiRouting routing;
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> sent;
    const auto drain = [&](int now) {
        while (port->dispatch(now, [&](auto packet) { sent.push_back(packet); })) {}
    };
    routing.begin(table.get(), 1000000, 480, 48000, true);
    routing.render(old, 0, 480, 0, 0, 0, old.frames, true, 0, 12);
    routing.finish();
    drain(1000000);
    REQUIRE(sent == std::vector<MidiPacket>{{0x90, 68, 96}});
    routing.change_song(12);
    song.sources[0].notes[0].data.pitch = 70;
    const auto next = prepare_playback(song, 48000, catalog);
    table = routing.prepare(song, ports, table.get(), true);
    routing.begin(table.get(), 1010000, 480, 48000, true);
    routing.render(old, 0, 240, 0, 0, 0, old.frames, true, 0, 12);
    routing.render(next, 0, 240, 240, 0, 0, next.frames, false, 0, 13);
    routing.finish();
    drain(1014999);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0x80, 68, 0}) == 1);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0x90, 68, 96}) == 1);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0x90, 70, 96}) == 0);
    drain(1015000);
    CHECK(sent.back() == MidiPacket{0x90, 70, 96});
    routing.cancel();
    routing.begin(table.get(), 1020000, 480, 48000, false);
    routing.finish();
    drain(1020000);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0x80, 70, 0}) == 1);
}

TEST_CASE("Clock routing in the audio callback allocates nothing", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {1920}, 48000, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, -50, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    begin_allocation_count();
    for (std::uint64_t frame = 0; frame < 48000; frame += 128) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(128, 48000 - frame));
        routing.begin(table.get(), 1000000 + frame * 1000000 / 48000, static_cast<unsigned>(count), 48000, true);
        routing.render(plan, frame, count, 0, 256, 128, plan.frames, frame == 0, 0, 1);
        routing.finish();
    }
    const auto allocations = end_allocation_count();
    CHECK(allocations == 0);
    CHECK_FALSE(routing.overload.load());
}

TEST_CASE("Clock does not change a live MIDI take", "[unit][midi-clock]") {
    using namespace kj;
    struct Recorded {
        std::uint64_t frame;
        ProcessorEventKind kind;
        unsigned pitch, value;
        bool on;
        bool operator==(const Recorded&) const = default;
    };
    const auto record = [](bool clock) {
        Project song{"Clock", 120000, 2, {{{1}, "A", {}, audio_only_device}}};
        song.tracks[0].midi_output = {"x", "x", 1, 128, 128, 128};
        const TempoPoint tempo{{1}, {}, 120000};
        PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
        auto port = std::make_shared<MidiOutbox<>>();
        MidiRouting routing;
        MidiRouting::Connections ports{{"x", {port, 0, clock}}};
        auto table = routing.prepare(song, ports, nullptr);
        auto bus = std::make_unique<LiveInputs>();
        LivePerformance live;
        MidiCapture capture(64);
        capture.advance(4800);
        bus->capture = &capture;
        bus->context = &routing;
        bus->forward = [](void* context, TrackId track, ProcessorEvent event) noexcept {
            static_cast<MidiRouting*>(context)->live(track, event);
        };
        for (std::uint64_t frame = 0; frame < 6000; frame += 128) {
            const auto stamp = 1000000 + frame * 1000000 / 48000;
            if (frame == 256 || frame == 1024) {
                const std::uint8_t bytes[]{static_cast<std::uint8_t>(frame == 256 ? 0x90 : 0x80), 60, 100};
                bus->queues[1].push(*parse_midi_input(bytes, stamp - 500));
            }
            routing.begin(table.get(), stamp, 128, 48000, true);
            capture.begin(stamp, 48000, 0);
            live.collect(*bus, stamp, 48000, 128, false, {1});
            routing.render(plan, frame, 128, 0, 0, 0, plan.frames, frame == 0, 0, 1);
            routing.finish();
            capture.advance(128);
            while (port->dispatch(static_cast<std::int64_t>(stamp), [](auto) {})) {}
        }
        std::vector<Recorded> result;
        for (const auto& event : capture.events()) result.push_back({event.frame, event.kind, event.pitch, event.value, event.on});
        return result;
    };
    const auto without = record(false), with = record(true);
    REQUIRE(without.size() == 2);
    CHECK(with == without);
}
