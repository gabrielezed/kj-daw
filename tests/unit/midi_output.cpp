#include <kj/midi_routing.hpp>
#include <kj/midi_output.hpp>
#include <kj/live_monitor.hpp>
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <vector>

namespace {
using namespace kj;

TEST_CASE("MIDI deadlines follow device time with bounded phase error", "[unit][midi-output]") {
    for (unsigned rate : {44100u, 48000u}) {
        for (unsigned frames : {128u, 512u}) {
            MidiPresentationTime time;
            double worst{};
            const double period = 1'000'000.0 / rate;
            for (unsigned frame = 0; frame < rate * 600; frame += frames) {
                const double actual = 1'000'000 + frame * period * 1.0001;
                const double jitter = (frame / frames) % 2 ? 200 : -200;
                time.observe(static_cast<std::uint64_t>(std::llround(actual + jitter)), frames, rate);
                for (int offset : {-50, 20}) {
                    const auto due = time.deadline(17, 256, 512, offset);
                    const auto expected = actual + 785 * period + offset * 1000;
                    worst = std::max(worst, std::abs(static_cast<double>(due) - expected));
                }
            }
            CHECK(worst < 205);
        }
    }
}

TEST_CASE("Immediate messages bypass future packets and cancelled generations release every attack",
          "[unit][midi-output]") {
    MidiOutbox<4> port;
    std::vector<MidiPacket> sent;
    auto drain = [&](int now) {
        while (port.dispatch(now, [&](MidiPacket packet) { sent.push_back(packet); })) {}
    };
    const MidiPacket on = output_message(2, {0, 60, 99, 1, true});
    const MidiPacket off{0x81, 60, 0};
    const MidiPacket program{0xc1, 23, 0};
    REQUIRE(port.enqueue(program, 100));
    REQUIRE(port.enqueue(on, 100));
    REQUIRE(port.enqueue(on));
    drain(99);
    REQUIRE(sent == std::vector<MidiPacket>{on});
    drain(100);
    REQUIRE(sent == std::vector<MidiPacket>{on, program, on});
    for (int i = 0; i < 4; ++i) REQUIRE(port.enqueue(on, 200));
    CHECK_FALSE(port.enqueue(off, 201));
    drain(101);
    drain(300);
    CHECK(sent == std::vector<MidiPacket>{on, program, on, {0xb1, 64, 0}, {0xb1, 66, 0},
                                          off, off, {0xe1, 0, 64}});
    sent.clear();
    REQUIRE(port.enqueue(on, 500));
    port.cancel();
    REQUIRE(port.enqueue(on, 400));
    REQUIRE(port.enqueue(off, 450));
    drain(600);
    port.cancel();
    drain(601);
    CHECK(std::count(sent.begin(), sent.end(), on) == 1);
    CHECK(std::count(sent.begin(), sent.end(), off) == 1);
}
}

TEST_CASE("A stalled MIDI driver does not delay a second endpoint", "[unit][midi-output]") {
    using namespace std::chrono_literals;
    std::atomic<bool> entered{}, resume{}, delivered{};
    auto wait = [](const std::atomic<bool>& flag) {
        const auto limit = std::chrono::steady_clock::now() + 2s;
        while (!flag.load() && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(1ms);
        return flag.load();
    };
    kj::MidiSender slow([&](kj::MidiPacket packet) {
        if (packet.status != 0x90) return;
        entered = true;
        wait(resume);
    });
    kj::MidiSender fast([&](kj::MidiPacket packet) {
        if (packet.status == 0x90) delivered = true;
    });
    REQUIRE(slow.producer().enqueue({0x90, 60, 100}));
    REQUIRE(wait(entered));
    REQUIRE(fast.producer().enqueue({0x90, 61, 100}));
    CHECK(wait(delivered));
    resume = true;
}

TEST_CASE("A dropout reanchors deadlines on the first returning block", "[unit][midi-output]") {
    kj::MidiPresentationTime time;
    CHECK_FALSE(time.observe(1000000, 512, 48000));
    CHECK(time.observe(1210667, 512, 48000));
    for (int i = 0; i <= 20; ++i) {
        const auto now = 1210667 + std::llround(i * 512000.0 / 48);
        if (i) CHECK_FALSE(time.observe(static_cast<std::uint64_t>(now), 512, 48000));
        CHECK(std::abs(time.deadline(0, 0, 480, 0) - now - 10000) <= 1);
    }
}

TEST_CASE("Cancelling one track preserves its neighbour on the same channel", "[unit][midi-output]") {
    kj::MidiOutbox<8> port;
    std::vector<kj::MidiPacket> sent;
    auto drain = [&](int now) {
        while (port.dispatch(now, [&](auto packet) { sent.push_back(packet); })) {}
    };
    const kj::MidiPacket on{0x92, 60, 90}, off{0x82, 60, 0};
    REQUIRE(port.enqueue(on, 1, 3));
    REQUIRE(port.enqueue(on, 1, 4));
    REQUIRE(port.enqueue(on, 2, 3));
    REQUIRE(port.enqueue(off, 3, 4));
    drain(1);
    port.cancel(3);
    drain(2);
    CHECK(sent == std::vector<kj::MidiPacket>{on, on, off});
    drain(3);
    CHECK(sent == std::vector<kj::MidiPacket>{on, on, off, off});
    port.cancel(4);
    drain(4);
    CHECK(sent.back() == kj::MidiPacket{0xe2, 0, 64});
}

TEST_CASE("Returned MIDI is filtered before monitoring and recording", "[unit][midi-output]") {
    kj::MidiEchoFilter echo;
    constexpr auto time = (std::uint64_t{1} << 40) - 1000;
    echo.remember({0x93, 60, 110}, time);
    CHECK(echo.echoed({0x93, 60, 110}, time+2000));
    CHECK_FALSE(echo.echoed({0x93, 60, 111}, time+2000));
    CHECK_FALSE(echo.echoed({0x94, 60, 110}, time+2000));
    CHECK_FALSE(echo.echoed({0x93, 60, 110}, time+30000));
    echo.remember({0x83, 60, 0}, time+50000);
    CHECK(echo.echoed({0x93, 60, 0}, time+51000));
    CHECK(echo.echoed({0x83, 60, 64}, time+51000));
}

TEST_CASE("Scheduled release leaves the same key held live", "[unit][midi-output]") {
    kj::MidiOutbox<4> box;
    const kj::MidiPacket attack{0x90, 60, 90}, release{0x80, 60, 0};
    constexpr unsigned live = kj::MidiOutbox<4>::live_slot(2);
    std::vector<kj::MidiPacket> events;
    const auto drain = [&] {
        while (box.dispatch(100, [&](auto packet) { events.push_back(packet); })) {}
    };
    REQUIRE(box.enqueue(attack, {}, live));
    REQUIRE(box.enqueue(attack, 98, 2));
    REQUIRE(box.enqueue({}, 99, 2));
    drain();
    CHECK(events == std::vector<kj::MidiPacket>{attack, attack, release});
    REQUIRE(box.enqueue(release, {}, live));
    drain();
    CHECK(events == std::vector<kj::MidiPacket>{attack, attack, release, release});
}

TEST_CASE("The desktop routing lifecycle releases exactly the withdrawn voices", "[unit][midi-output]") {
    using namespace kj;
    Project song{"Routes", 120000, 3, {{{1}, "A", {}, audio_only_device}, {{2}, "B", {}, audio_only_device}}};
    auto& a = song.tracks[0];
    auto& b = song.tracks[1];
    a.midi_output = {"x", "y", 1, 128, 128, 2};
    b.midi_output = {"x", "y", 1, 128, 128, 3};
    MidiRouting routing;
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting::Connections ports;
    auto table = routing.prepare(song, ports, nullptr);
    CHECK(table->empty());
    CHECK(routing.conflict.exchange(false));
    std::vector<MidiPacket> sent;
    const auto drain = [&] {
        while (port->dispatch(10000000, [&](auto packet) { sent.push_back(packet); })) {}
    };
    const auto update = [&](bool replace = false) {
        table = routing.prepare(song, ports, table.get(), replace);
        drain();
    };
    std::uint64_t time = 1000000;
    const auto play = [&](bool first, bool second, bool running = false) {
        routing.begin(table.get(), time, 480, 48000, running);
        time += 10000;
        if (first) routing.live(a.id, {0, 60, 100, 1, true});
        if (second) routing.live(b.id, {0, 65, 100, 2, true});
        routing.finish();
        drain();
    };
    const auto balance = [&](unsigned pitch) {
        const auto key = static_cast<std::uint8_t>(pitch);
        return std::count(sent.begin(), sent.end(), MidiPacket{0x90, key, 100}) -
               std::count(sent.begin(), sent.end(), MidiPacket{0x80, key, 0});
    };
    ports["x"] = {port, 0};
    update();
    play(true, true);
    REQUIRE(sent.size() == 4);
    CHECK(sent[0] == MidiPacket{0xc0, 2, 0});
    CHECK(sent[1] == MidiPacket{0xc0, 3, 0});
    a.mix.mute = true;
    update();
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 1);
    a.mix.mute = false;
    update();
    play(true, false);
    b.mix.solo = true;
    update();
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 1);
    b.mix.solo = false;
    update();
    play(true, false);
    a.midi_output.channel = 2;
    update();
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 1);
    a.midi_output.channel = 1;
    update();
    play(true, false);
    ports.at("x").offset_ms = -30;
    update();
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 0);
    play(true, true);
    ports.clear();
    update();
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 0);
    ports["x"] = {port, -30};
    update();
    play(false, false);
    CHECK(sent.back() == MidiPacket{0xc0, 3, 0});
    a.midi_output.program = 5;
    update();
    play(false, false);
    CHECK(sent.back() == MidiPacket{0xc0, 5, 0});
    play(true, true, true);
    play(false, false); // Pause or stop.
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 0);
    play(true, true);
    routing.cancel(); // Explicit seek or audio device removal.
    play(false, false);
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 0);
    play(true, true);
    update(true); // Reopen the same project or switch song with identical IDs.
    CHECK(balance(60) == 0);
    CHECK(balance(65) == 0);
}

TEST_CASE("A late callback shifts pending deadlines without releasing notes or recalling the patch", "[unit][midi-output]") {
    using namespace kj;
    Project song{"Late", 120000, 3, {{{1}, "A", {}, audio_only_device}}};
    song.tracks[0].midi_output = {"x", "y", 1, 128, 128, 7};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 0}}};
    auto table = routing.prepare(song, ports, nullptr);
    PlaybackPlan plan{48000, TempoIndex(song.tempos, 48000), {}, 1000, {}, {}, {}};
    PlaybackPlan::ExternalPart part{};
    part.id = song.tracks[0].id;
    part.sequence.events = {{0, {0, 60, 100, 1, true}},
                            {100, {0, 1, 42, 0, false, ProcessorEventKind::controller}},
                            {300, {0, 60, 0, 1, false}}};
    plan.external.push_back(part);
    std::vector<MidiPacket> sent;
    const auto drain = [&](std::int64_t now) {
        while (port->dispatch(now, [&](auto packet) { sent.push_back(packet); })) {}
    };
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.live(part.id, {0, 65, 99, 2, true});
    routing.render(plan, 0, 128, 0, 0, 0, 1000, false, 0, 1);
    routing.finish();
    drain(1000000);
    REQUIRE(sent == std::vector<MidiPacket>{{0x90, 65, 99}, {0xc0, 7, 0}, {0x90, 60, 100}});
    routing.begin(table.get(), 1005667, 128, 48000, true);
    routing.render(plan, 128, 128, 0, 0, 0, 1000, false, 0, 1);
    routing.finish();
    drain(1005082);
    REQUIRE(sent.size() == 3);
    drain(1005084);
    REQUIRE(sent.size() == 4);
    CHECK(sent.back() == MidiPacket{0xb0, 1, 42});
    routing.begin(table.get(), 1008334, 128, 48000, true);
    routing.render(plan, 256, 128, 0, 0, 0, 1000, false, 0, 1);
    routing.live(part.id, {0, 65, 0, 2, false});
    routing.finish();
    drain(1015000);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0xc0, 7, 0}) == 1);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0x80, 60, 0}) == 1);
    CHECK(std::count(sent.begin(), sent.end(), MidiPacket{0x80, 65, 0}) == 1);
}

TEST_CASE("An accepted input attack keeps its release despite an identical output echo", "[unit][midi-output]") {
    kj::MidiEchoFilter history;
    kj::MidiInputEchoGuard first, second;
    const kj::MidiPacket attack{0x90, 60, 100}, off{0x80, 60, 0};
    CHECK_FALSE(first.echoed(history, attack, 100000));
    CHECK_FALSE(first.echoed(history, attack, 100001));
    history.remember(off, 101000);
    CHECK(first.echoed(history, {0x80, 61, 0}, 102000) == false);
    CHECK(second.echoed(history, off, 102000));
    CHECK_FALSE(first.echoed(history, {0x90, 60, 0}, 102000));
    CHECK_FALSE(first.echoed(history, off, 102001));
    CHECK(first.echoed(history, off, 102002));
    history.remember(attack, 103000);
    CHECK(first.echoed(history, attack, 104000));
    CHECK(first.echoed(history, off, 104001));
}

TEST_CASE("A genuine release reaches live monitoring and recording after an output release", "[unit][midi-output]") {
    using namespace kj;
    MidiEchoFilter history;
    MidiInputEchoGuard guard;
    MidiReceiver receiver;
    auto bus = std::make_unique<LiveInputs>();
    LivePerformance live;
    MidiCapture capture(64);
    bus->capture = &capture;
    receiver.route(bus->queues[1], {"x", "x", 0}, "x", true);
    const auto receive = [&](MidiPacket p, std::uint64_t t) {
        if (guard.echoed(history, p, t)) return true;
        const std::uint8_t bytes[]{p.status, p.first, p.second};
        return receiver.receive(bus->queues[1], bytes, t);
    };
    capture.advance(4800);
    capture.begin(100000, 48000, 0);
    REQUIRE(receive({0x90, 60, 100}, 100000));
    live.collect(*bus, 100100, 48000, 128);
    REQUIRE(live.held());
    history.remember({0x80, 60, 0}, 102000);
    REQUIRE(receive({0x80, 60, 0}, 102001));
    const auto events = live.collect(*bus, 102667, 48000, 128);
    CHECK_FALSE(live.held());
    REQUIRE(events.size() == 1);
    CHECK_FALSE(events.front().on);
    capture.advance(128);
    CHECK(std::ranges::count_if(capture.events(), [](auto e) { return e.kind == ProcessorEventKind::note && !e.on; }) == 1);
}
