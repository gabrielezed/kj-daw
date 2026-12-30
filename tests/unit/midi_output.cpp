#include <kj/midi_routing.hpp>
#include <kj/midi_output.hpp>
#include <kj/live_monitor.hpp>
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <vector>
#include <iostream>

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
    for (int i = 0; i < 300; ++i) echo.remember({0xf8, 0, 0}, time + 1);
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

TEST_CASE("Clock messages keep their own priority, length and running state", "[unit][midi-clock]") {
    kj::MidiOutbox<4> port;
    std::vector<kj::MidiPacket> sent;
    const auto drain = [&](int now) {
        while (port.dispatch(now, [&](auto packet) { sent.push_back(packet); })) {}
    };
    CHECK(kj::MidiPacket{0xf8, 0, 0}.size() == 1);
    CHECK(kj::MidiPacket{0xfa, 0, 0}.size() == 1);
    CHECK(kj::MidiPacket{0xfb, 0, 0}.size() == 1);
    CHECK(kj::MidiPacket{0xfc, 0, 0}.size() == 1);
    CHECK(kj::MidiPacket{0xf2, 1, 2}.size() == 3);
    for (int i = 0; i < 4; ++i) REQUIRE(port.enqueue({0xb0, 1, 20}, 100));
    REQUIRE(port.enqueue_clock({0xfa, 0, 0}, 100));
    REQUIRE(port.enqueue_clock({0xf8, 0, 0}, 100));
    drain(100);
    REQUIRE(sent.size() == 6);
    CHECK(sent[0] == kj::MidiPacket{0xfa, 0, 0});
    CHECK(sent[1] == kj::MidiPacket{0xf8, 0, 0});
    port.cancel_clock();
    drain(100);
    CHECK(sent.back() == kj::MidiPacket{0xfc, 0, 0});
    const auto before = sent.size();
    port.cancel_clock();
    drain(100);
    CHECK(sent.size() == before);
}

TEST_CASE("Clock joins at the next sixteenth and uses MIDI song position byte order", "[unit][midi-clock]") {
    using namespace kj;
    const TempoPoint tempo{{1}, {}, 120000};
    const TempoIndex timing({&tempo, 1}, 48000);
    for (const auto start : {1, 241, 16383 * 240, 16384 * 240}) {
        MidiOutbox<> port;
        MidiClockSchedule schedule;
        MidiPresentationTime time;
        const auto frame = timing.frame({start}).value;
        bool warning{};
        std::vector<MidiPacket> sent;
        for (std::uint64_t relative = 0; relative < 8000 && sent.empty(); relative += 128) {
            time.observe(1000000 + relative * 1000000 / 48000, 128, 48000);
            REQUIRE(schedule.block(port, timing, time, 48000, 0, frame + relative, 128, 0, 0, 0,
                                   0, frame + 100000, MidiClockLoop::none, false, warning));
            while (port.dispatch(2000000, [&](auto p) { sent.push_back(p); })) {}
        }
        if (start >= 16384 * 240) {
            CHECK(warning);
            CHECK(sent == std::vector<MidiPacket>{{0xf8, 0, 0}});
        } else {
            const auto position = static_cast<unsigned>((start + 239) / 240);
            REQUIRE(sent.size() == 3);
            CHECK(sent[0] == MidiPacket{0xf2, static_cast<std::uint8_t>(position & 127), static_cast<std::uint8_t>(position >> 7)});
            CHECK(sent[1] == MidiPacket{0xfb, 0, 0});
            CHECK(sent[2] == MidiPacket{0xf8, 0, 0});
        }
    }
}

TEST_CASE("Clock grid follows stepped and ramped tempo without accumulated rounding", "[unit][midi-clock]") {
    using namespace kj;
    const std::array<TempoPoint, 4> points{{{{1}, {}, 120000, true}, {{2}, {3840}, 90000},
                                            {{3}, {9600}, 150000, true}, {{4}, {19200}, 110000}}};
    for (unsigned rate : {44100u, 48000u}) for (unsigned size : {64u, 128u, 512u})
    for (int offset : {-50, 0, 20}) {
        const TempoIndex timing(points, rate);
        MidiOutbox<> port;
        MidiClockSchedule schedule;
        MidiPresentationTime time;
        const std::uint64_t end = std::uint64_t{rate} * 600;
        bool warning{}, match = true, queued = true;
        std::int64_t index{};
        unsigned starts{}, stops{};
        std::int64_t start_time{}, first_pulse{};
        auto send = [&](MidiPacket p, std::int64_t actual) {
            if (p.status == 0xfa) { ++starts; start_time = actual; }
            if (p.status == 0xfc) ++stops;
            if (p.status != 0xf8) return;
            if (index == 0) first_pulse = actual;
            const auto frame = timing.frame({40 * index++}).value;
            const auto expected = 1000000 + std::llround(static_cast<double>(frame + 384) * 1000000 / rate) + offset * 1000;
            match &= std::abs(actual - expected) <= static_cast<std::int64_t>(1000000 / rate + 2);
        };
        for (std::uint64_t frame = 0; frame < end; frame += size) {
            const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(size, end - frame));
            time.observe(1000000 + static_cast<std::uint64_t>(std::llround(static_cast<double>(frame) * 1000000 / rate)),
                         static_cast<unsigned>(length), rate);
            queued &= schedule.block(port, timing, time, rate, offset, frame, length, 0, 256, 128,
                                     0, end, MidiClockLoop::none, false, warning);
            // Only the initial publication changes the epoch in this run.
            if (frame == 0) port.dispatch(0, [&](auto p) { send(p, 0); });
            while (const auto when = port.next_clock_deadline())
                port.dispatch(*when, [&](auto p) { send(p, *when); });
        }
        const auto last_tick = timing.tick({end - 1}).value;
        CHECK(queued);
        CHECK(index == last_tick / 40 + 1);
        CHECK(match);
        CHECK(starts == 1);
        CHECK(first_pulse - start_time == 1000);
        CHECK(stops == 1);
        CHECK_FALSE(warning);
    }
}

TEST_CASE("Clock overflow stops once and can rejoin without affecting notes", "[unit][midi-clock]") {
    kj::MidiOutbox<4> port;
    std::vector<kj::MidiPacket> events;
    const auto drain = [&](int now) {
        while (port.dispatch(now, [&](auto p) { events.push_back(p); })) {}
    };
    REQUIRE(port.enqueue({0x90, 60, 100}));
    REQUIRE(port.enqueue_clock({0xfa, 0, 0}, 1));
    drain(1);
    for (int i = 0; i < 4; ++i) REQUIRE(port.enqueue_clock({0xf8, 0, 0}, 100 + i));
    CHECK_FALSE(port.enqueue_clock({0xf8, 0, 0}, 104));
    drain(5);
    CHECK(std::ranges::count(events, kj::MidiPacket{0xfc, 0, 0}) == 1);
    CHECK(std::ranges::count(events, kj::MidiPacket{0x80, 60, 0}) == 0);
    REQUIRE(port.enqueue_clock({0xf2, 1, 0}, 6));
    REQUIRE(port.enqueue_clock({0xfb, 0, 0}, 6));
    REQUIRE(port.enqueue_clock({0xf8, 0, 0}, 7));
    drain(7);
    REQUIRE(events.size() >= 3);
    CHECK(events[events.size()-3] == kj::MidiPacket{0xf2, 1, 0});
    CHECK(events[events.size()-2] == kj::MidiPacket{0xfb, 0, 0});
    CHECK(events.back() == kj::MidiPacket{0xf8, 0, 0});
    port.cancel_clock();
    drain(8);
    CHECK(std::ranges::count(events, kj::MidiPacket{0xfc, 0, 0}) == 2);
    CHECK(std::ranges::count(events, kj::MidiPacket{0x80, 60, 0}) == 0);
}

TEST_CASE("Clock-only ports shift pending messages on late callbacks", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto clock_port = std::make_shared<MidiOutbox<>>();
    auto silent_port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"a", {clock_port, 20, true}}, {"b", {silent_port, -50, false}}};
    auto table = routing.prepare(song, ports, nullptr);
    REQUIRE(table->empty());
    const auto unchanged = routing.prepare(song, ports, table.get());
    CHECK(*table == *unchanged);
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, 0, 128, 0, 256, 128, plan.frames, true, 0, 1);
    routing.finish();
    std::vector<MidiPacket> sent;
    const auto send = [&](auto p) { sent.push_back(p); };
    clock_port->dispatch(0, send);
    REQUIRE(clock_port->next_clock_deadline());
    const auto first = *clock_port->next_clock_deadline();
    routing.begin(table.get(), 1005667, 128, 48000, true);
    routing.render(plan, 128, 128, 0, 256, 128, plan.frames, false, 0, 1);
    routing.finish();
    REQUIRE(clock_port->next_clock_deadline());
    CHECK(*clock_port->next_clock_deadline() - first == 3000);
    routing.begin(table.get(), 1208334, 128, 48000, true);
    routing.render(plan, 256, 128, 0, 256, 128, plan.frames, false, 0, 1);
    routing.finish();
    CHECK(*clock_port->next_clock_deadline() - first == 203000);
    CHECK_FALSE(silent_port->next_clock_deadline());
    while (clock_port->dispatch(1300000, send)) {}
    CHECK(std::ranges::count(sent, MidiPacket{0xfa, 0, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xf8, 0, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 0);
    routing.cancel();
    routing.begin(table.get(), 1211001, 128, 48000, false);
    routing.finish();
    while (clock_port->dispatch(1300001, send)) {}
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 1);
}

TEST_CASE("Pattern and recording loop seams send their specified transport messages", "[unit][midi-clock]") {
    using namespace kj;
    const TempoPoint tempo{{1}, {}, 120000};
    const TempoIndex timing({&tempo, 1}, 48000);
    const auto run = [&](MidiClockLoop kind, std::int64_t start_tick, std::int64_t end_tick, unsigned loops = 2) {
        MidiOutbox<> port;
        MidiClockSchedule schedule;
        MidiPresentationTime time;
        std::vector<MidiPacket> sent;
        const auto start = timing.frame({start_tick}).value;
        const auto end = timing.frame({end_tick}).value;
        const auto length = end - start;
        std::uint64_t cursor = start, elapsed{};
        bool warning{};
        while (elapsed < length * loops + length / 2) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>({128, end - cursor, length * loops + length / 2 - elapsed}));
            time.observe(1000000 + elapsed * 1000000 / 48000, static_cast<unsigned>(count), 48000);
            CHECK(schedule.block(port, timing, time, 48000, 0, cursor, count, 0, 0, 0,
                                 start, end, kind, false, warning));
            port.dispatch(0, [&](auto p) { sent.push_back(p); });
            while (const auto when = port.next_clock_deadline()) port.dispatch(*when, [&](auto p) { sent.push_back(p); });
            elapsed += count;
            cursor += count;
            if (cursor == end) cursor = start;
        }
        CHECK_FALSE(warning);
        return sent;
    };
    const auto count = [](const auto& events, std::uint8_t status) {
        return std::ranges::count_if(events, [status](auto p) { return p.status == status; });
    };
    const auto aligned = run(MidiClockLoop::pattern, 0, 240);
    CHECK(count(aligned, 0xfa) == 1);
    CHECK(count(aligned, 0xfc) == 0);
    CHECK(count(aligned, 0xf8) == 15);
    const auto uneven = run(MidiClockLoop::pattern, 0, 250);
    CHECK(count(uneven, 0xfa) == 3);
    CHECK(count(uneven, 0xfc) == 2);
    CHECK(count(uneven, 0xf8) == 18);
    const auto from_zero = run(MidiClockLoop::recording, 0, 240);
    CHECK(count(from_zero, 0xfa) == 1);
    CHECK(count(from_zero, 0xf2) == 2);
    CHECK(count(from_zero, 0xfb) == 2);
    CHECK(count(from_zero, 0xfc) == 2);
    const auto tiny_pattern = run(MidiClockLoop::pattern, 0, 3, 20);
    CHECK(count(tiny_pattern, 0xfa) == 21);
    CHECK(count(tiny_pattern, 0xfc) == 20);
    CHECK(count(tiny_pattern, 0xf8) == 21);
    const auto recording = run(MidiClockLoop::recording, 101, 500);
    CHECK(count(recording, 0xf2) == 3);
    CHECK(count(recording, 0xfb) == 3);
    CHECK(count(recording, 0xfc) == 2);
    const auto short_loop = run(MidiClockLoop::recording, 101, 200);
    CHECK(count(short_loop, 0xf8) > 0);
    CHECK(count(short_loop, 0xfa) == 0);
    CHECK(count(short_loop, 0xfb) == 0);
    CHECK(count(short_loop, 0xfc) == 0);
    const auto tiny = run(MidiClockLoop::recording, 1, 4, 20);
    CHECK(count(tiny, 0xf8) == 1);
    CHECK(count(tiny, 0xf2) == 0);
    CHECK(count(tiny, 0xfb) == 0);
    CHECK(count(tiny, 0xfc) == 0);
}

TEST_CASE("Graph rebuild and contiguous tempo replacement keep the clock transport running", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint fast{{1}, {}, 120000}, slow{{1}, {}, 100000};
    PlaybackPlan first{48000, TempoIndex({&fast, 1}, 48000), {9600}, 240000, {}, {}, {}};
    PlaybackPlan second{48000, TempoIndex({&slow, 1}, 48000), {9600}, 288000, {}, {}, {}};
    first.clock_tempo_signature = 1;
    second.clock_tempo_signature = 2;
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"a", {port, 0, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> sent;
    const auto drain = [&] { while (port->dispatch(2000000, [&](auto p) { sent.push_back(p); })) {} };
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(first, 0, 128, 0, 0, 0, first.frames, true, 0, 1);
    routing.finish();
    drain();
    REQUIRE(sent == std::vector<MidiPacket>{{0xfa, 0, 0}, {0xf8, 0, 0}});
    // Compensation warm-up revisits the same processed frame.
    routing.begin(table.get(), 1002667, 128, 48000, true);
    routing.render(first, 0, 128, 0, 0, 0, first.frames, true, 0, 2);
    routing.finish();
    drain();
    CHECK(sent.size() == 2);
    routing.begin(table.get(), 1005334, 128, 48000, true);
    routing.render(second, 128, 128, 0, 0, 0, second.frames, true, 0, 3);
    routing.finish();
    drain(); // The sender acknowledges the new plan without a Stop.
    for (std::uint64_t frame = 256; frame < 1300; frame += 128) {
        routing.begin(table.get(), 1005334 + frame * 1000000 / 48000, 128, 48000, true);
        routing.render(second, frame, 128, 0, 0, 0, second.frames, false, 0, 3);
        routing.finish();
        drain();
    }
    CHECK(std::ranges::count(sent, MidiPacket{0xfa, 0, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xfb, 0, 0}) == 0);
    CHECK(std::ranges::count(sent, MidiPacket{0xf2, 0, 0}) == 0);
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 0);
    CHECK(std::ranges::count(sent, MidiPacket{0xf8, 0, 0}) == 2);
}

TEST_CASE("Measure MIDI sender clock lateness with a fake sink", "[unit][midi-clock-jitter]") {
    using namespace std::chrono;
    constexpr std::size_t count = 128;
    constexpr std::int64_t interval = 10000;
    const auto now = [] { return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count(); };
    const auto first = now() + 100000;
    std::array<std::int64_t, count> late{};
    std::atomic<std::size_t> received{};
    kj::MidiSender sender([&](kj::MidiPacket p) {
        if (p.status != 0xf8) return;
        const auto i = received.load(std::memory_order_relaxed);
        if (i < count) {
            late[i] = now() - (first + static_cast<std::int64_t>(i) * interval);
            received.store(i + 1, std::memory_order_release);
        }
    });
    REQUIRE(sender.producer().enqueue_clock({0xfa, 0, 0}, first - 1000));
    for (std::size_t i = 0; i < count; ++i)
        REQUIRE(sender.producer().enqueue_clock({0xf8, 0, 0}, first + static_cast<std::int64_t>(i) * interval));
    const auto deadline = steady_clock::now() + seconds(10);
    while (received.load(std::memory_order_acquire) < count && steady_clock::now() < deadline)
        std::this_thread::sleep_for(milliseconds(2));
    REQUIRE(received.load(std::memory_order_acquire) == count);
    std::ranges::sort(late);
    std::cout << "MIDI_CLOCK_FAKE_SINK_US median=" << late[count/2]
              << " p99=" << late[(count * 99 + 99) / 100 - 1] << " max=" << late.back() << std::endl;
}

TEST_CASE("Two independent clock ports use their own offsets", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto early = std::make_shared<MidiOutbox<>>();
    auto late = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"a", {early, -50, true}}, {"b", {late, 20, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, 0, 128, 0, 256, 128, plan.frames, true, 0, 1);
    routing.finish();
    const auto discard = [](auto) {};
    early->dispatch(0, discard);
    late->dispatch(0, discard);
    REQUIRE(early->next_clock_deadline());
    REQUIRE(late->next_clock_deadline());
    CHECK(*late->next_clock_deadline() - *early->next_clock_deadline() == 70000);
}

TEST_CASE("A blocked clock port cannot delay a second sender", "[unit][midi-clock]") {
    using namespace std::chrono_literals;
    std::atomic<bool> entered{}, resume{}, delivered{};
    const auto wait = [](const std::atomic<bool>& flag) {
        const auto limit = std::chrono::steady_clock::now() + 2s;
        while (!flag.load() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(1ms);
        return flag.load();
    };
    kj::MidiSender slow([&](kj::MidiPacket p) { if (p.status == 0xf8) { entered = true; wait(resume); } });
    kj::MidiSender fast([&](kj::MidiPacket p) { if (p.status == 0xf8) delivered = true; });
    REQUIRE(slow.producer().enqueue_clock({0xf8, 0, 0}, 0));
    const auto stalled = wait(entered);
    if (!stalled) resume = true;
    REQUIRE(stalled);
    REQUIRE(fast.producer().enqueue_clock({0xf8, 0, 0}, 0));
    const auto independent = wait(delivered);
    resume = true;
    CHECK(independent);
}

TEST_CASE("A withdrawn clock block cannot rearm a port", "[unit][midi-clock]") {
    kj::MidiOutbox<4> port;
    std::vector<kj::MidiPacket> events;
    const auto drain = [&] { while (port.dispatch(100, [&](auto p) { events.push_back(p); })) {} };
    REQUIRE(port.enqueue_clock({0xfa, 0, 0}, 1));
    drain();
    const auto stale = port.clock_generation();
    port.cancel_clock();
    REQUIRE(port.enqueue_clock({0xf8, 0, 0}, 2, 0, stale));
    drain();
    CHECK(events == std::vector<kj::MidiPacket>{{0xfa, 0, 0}, {0xfc, 0, 0}});
}

TEST_CASE("Pause clears read-ahead pulses and sends exactly one Stop", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, -50, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> events;
    const auto drain = [&](std::int64_t now) { while (port->dispatch(now, [&](auto p) { events.push_back(p); })) {} };
    for (std::uint64_t frame = 0; frame <= 512; frame += 128) {
        const auto now = 1000000 + frame * 1000000 / 48000;
        routing.begin(table.get(), now, 128, 48000, true);
        routing.render(plan, frame, 128, 0, 0, 0, plan.frames, frame == 0, 0, 1);
        routing.finish();
        drain(static_cast<std::int64_t>(now));
    }
    REQUIRE(std::ranges::count(events, MidiPacket{0xfa, 0, 0}) == 1);
    REQUIRE(port->next_clock_deadline());
    const auto before = std::ranges::count(events, MidiPacket{0xf8, 0, 0});
    routing.cancel();
    routing.begin(table.get(), 1011000, 128, 48000, false);
    routing.finish();
    drain(2000000);
    CHECK(std::ranges::count(events, MidiPacket{0xf8, 0, 0}) == before);
    CHECK(std::ranges::count(events, MidiPacket{0xfc, 0, 0}) == 1);
    routing.begin(table.get(), 1013667, 128, 48000, false);
    routing.finish();
    drain(2000000);
    CHECK(std::ranges::count(events, MidiPacket{0xfc, 0, 0}) == 1);
}

TEST_CASE("A retired song cannot send clock alongside its replacement", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    plan.clock_tempo_signature = 1;
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 0, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> events;
    const auto drain = [&] { while (port->dispatch(2000000, [&](auto p) { events.push_back(p); })) {} };
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, 0, 128, 0, 0, 0, plan.frames, true, 0, 1);
    routing.finish();
    drain();
    routing.change_song(1);
    routing.begin(table.get(), 1002667, 128, 48000, true);
    routing.render(plan, 128, 128, 0, 0, 0, plan.frames, false, 0, 1);
    routing.render(plan, 128, 128, 0, 0, 0, plan.frames, false, 0, 2);
    routing.finish();
    drain();
    for (std::uint64_t frame = 256; frame < 1152; frame += 128) {
        routing.begin(table.get(), 1000000 + frame * 1000000 / 48000, 128, 48000, true);
        routing.render(plan, frame, 128, 0, 0, 0, plan.frames, false, 0, 2);
        routing.finish();
        drain();
    }
    CHECK(std::ranges::count(events, MidiPacket{0xfa, 0, 0}) == 1);
    CHECK(std::ranges::count(events, MidiPacket{0xf8, 0, 0}) == 2);
    CHECK(std::ranges::count(events, MidiPacket{0xfc, 0, 0}) == 0);
}

TEST_CASE("A newly enabled clock joins a running project at its next sixteenth", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 0, false}}};
    auto table = routing.prepare(song, ports, nullptr);
    const auto start = plan.timing.frame({241}).value;
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, start, 128, 0, 0, 0, plan.frames, true, 0, 1);
    routing.finish();
    CHECK_FALSE(port->next_clock_deadline());
    ports.at("x").clock = true;
    table = routing.prepare(song, ports, table.get());
    std::vector<MidiPacket> sent;
    for (std::uint64_t relative = 128; relative < 7000 && sent.empty(); relative += 128) {
        routing.begin(table.get(), 1000000 + relative * 1000000 / 48000, 128, 48000, true);
        routing.render(plan, start + relative, 128, 0, 0, 0, plan.frames, false, 0, 1);
        routing.finish();
        while (port->dispatch(2000000, [&](auto p) { sent.push_back(p); })) {}
    }
    REQUIRE(sent.size() == 3);
    CHECK(sent[0] == MidiPacket{0xf2, 2, 0});
    CHECK(sent[1] == MidiPacket{0xfb, 0, 0});
    CHECK(sent[2] == MidiPacket{0xf8, 0, 0});
}

TEST_CASE("A noncontiguous tempo replacement stops and resumes at a representable position", "[unit][midi-clock]") {
    using namespace kj;
    const TempoPoint tempo{{1}, {}, 120000};
    const TempoIndex timing({&tempo, 1}, 48000);
    MidiPresentationTime time;
    MidiClockSchedule schedule;
    MidiOutbox<> port;
    bool warning{};
    std::vector<MidiPacket> sent;
    const auto drain = [&] { while (port.dispatch(2000000, [&](auto p) { sent.push_back(p); })) {} };
    time.observe(1000000, 128, 48000);
    REQUIRE(schedule.block(port, timing, time, 48000, 0, 0, 128, 0, 0, 0, 0, 100000,
                           MidiClockLoop::none, false, warning));
    drain();
    schedule.retime(port, false);
    drain();
    for (std::uint64_t frame = 5000; frame < 6500; frame += 128) {
        time.observe(1000000 + frame * 1000000 / 48000, 128, 48000);
        REQUIRE(schedule.block(port, timing, time, 48000, 0, frame, 128, 0, 0, 0, 0, 100000,
                               MidiClockLoop::none, false, warning));
        drain();
    }
    REQUIRE(sent.size() >= 6);
    CHECK(sent[0] == MidiPacket{0xfa, 0, 0});
    CHECK(sent[1] == MidiPacket{0xf8, 0, 0});
    CHECK(sent[2] == MidiPacket{0xfc, 0, 0});
    CHECK(sent[3] == MidiPacket{0xf2, 1, 0});
    CHECK(sent[4] == MidiPacket{0xfb, 0, 0});
    CHECK(sent[5] == MidiPacket{0xf8, 0, 0});
}

TEST_CASE("Count-in produces no clock until the first playback block", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 0, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> sent;
    const auto drain = [&] { while (port->dispatch(2000000, [&](auto p) { sent.push_back(p); })) {} };
    for (unsigned i = 0; i < 8; ++i) {
        routing.begin(table.get(), 1000000 + i * 10000, 480, 48000, true);
        routing.finish();
        drain();
    }
    CHECK(sent.empty());
    routing.begin(table.get(), 1080000, 480, 48000, true);
    routing.render(plan, 0, 480, 0, 0, 0, plan.frames, true, 0, 1);
    routing.finish();
    drain();
    CHECK(sent == std::vector<MidiPacket>{{0xfa, 0, 0}, {0xf8, 0, 0}});
}

TEST_CASE("A timed song end keeps the last pulse and Stop on the audio timeline", "[unit][midi-clock]") {
    using namespace kj;
    const TempoPoint tempo{{1}, {}, 120000};
    TempoIndex timing({&tempo, 1}, 48000);
    MidiClockSchedule schedule;
    MidiPresentationTime time;
    MidiOutbox<> port;
    std::vector<std::pair<MidiPacket, std::int64_t>> sent;
    bool warning{};
    const std::uint64_t end = 2100;
    for (std::uint64_t frame = 0; frame < end; frame += 128) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(128, end - frame));
        time.observe(1000000 + frame * 1000000 / 48000, static_cast<unsigned>(count), 48000);
        REQUIRE(schedule.block(port, timing, time, 48000, 20, frame, count, 0, 256, 128, 0, end,
                               MidiClockLoop::none, false, warning));
        port.dispatch(0, [&](auto p) { sent.emplace_back(p, 0); });
        while (const auto when = port.next_clock_deadline())
            port.dispatch(*when, [&](auto p) { sent.emplace_back(p, *when); });
    }
    REQUIRE(sent.size() == 5);
    CHECK(sent[3].first == MidiPacket{0xf8, 0, 0});
    CHECK(sent[4].first == MidiPacket{0xfc, 0, 0});
    CHECK(std::abs(sent[4].second - (1020000 + std::llround((2100.0 + 384) * 1000000 / 48000))) <= 2);
}

TEST_CASE("A graph change preserves clock phase across very short recording loops", "[unit][midi-clock]") {
    using namespace kj;
    const TempoPoint tempo{{1}, {}, 120000};
    const TempoIndex timing({&tempo, 1}, 48000);
    const auto start = timing.frame({1}).value;
    const auto end = timing.frame({4}).value;
    const auto length = end - start;
    const auto run = [&](bool replace) {
        MidiOutbox<> port;
        MidiClockSchedule schedule;
        MidiPresentationTime time;
        std::vector<std::int64_t> pulses;
        bool warning{};
        for (std::uint64_t pass = 0; pass < 25; ++pass) {
            time.observe(1000000 + pass * length * 1000000 / 48000, static_cast<unsigned>(length), 48000);
            if (replace && pass == 10) schedule.retime(port, true);
            REQUIRE(schedule.block(port, timing, time, 48000, 0, start, static_cast<std::size_t>(length), 0,
                                   0, 0, start, end, MidiClockLoop::recording, false, warning));
            // Hold the acknowledgement over two wraps to exercise the audio
            // producer running ahead of a busy sender.
            if (replace && pass >= 10 && pass < 12) continue;
            port.dispatch(0, [&](auto) {});
            while (const auto when = port.next_clock_deadline())
                port.dispatch(*when, [&](auto p) { if (p.status == 0xf8) pulses.push_back(*when); });
        }
        CHECK_FALSE(warning);
        return pulses;
    };
    const auto baseline = run(false);
    const auto replaced = run(true);
    REQUIRE(baseline.size() == 1);
    REQUIRE(replaced.size() == baseline.size());
    CHECK(std::abs(baseline[0] - replaced[0]) <= 1);
}

TEST_CASE("Switching one clock off stops only that port", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto first = std::make_shared<MidiOutbox<>>();
    auto second = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"a", {first, 0, true}}, {"b", {second, 0, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, 0, 128, 0, 0, 0, plan.frames, true, 0, 1);
    routing.finish();
    std::vector<MidiPacket> a, b;
    const auto drain = [](auto& port, auto& sent) { while (port.dispatch(2000000, [&](auto p) { sent.push_back(p); })) {} };
    drain(*first, a);
    drain(*second, b);
    ports.at("a").clock = false;
    table = routing.prepare(song, ports, table.get());
    drain(*first, a);
    drain(*second, b);
    CHECK(std::ranges::count(a, MidiPacket{0xfc, 0, 0}) == 1);
    CHECK(std::ranges::count(b, MidiPacket{0xfc, 0, 0}) == 0);
    CHECK(std::ranges::count(b, MidiPacket{0xfa, 0, 0}) == 1);
}

TEST_CASE("Immediate stop withdraws the in-flight clock route", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 0, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> sent;
    const auto drain = [&] { while (port->dispatch(2000000, [&](auto p) { sent.push_back(p); })) {} };
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, 0, 128, 0, 0, 0, plan.frames, true, 0, 1);
    routing.finish();
    drain();
    routing.stop_clocks(table.get());
    drain();
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 1);
    routing.begin(table.get(), 1002667, 128, 48000, true);
    routing.render(plan, 1000, 128, 0, 0, 0, plan.frames, false, 0, 1);
    routing.finish();
    drain();
    CHECK(std::ranges::count(sent, MidiPacket{0xf8, 0, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 1);
    auto fresh = routing.prepare(song, ports, table.get());
    CHECK(*fresh != *table);
}

TEST_CASE("A missed routing handover preserves a pending clock correction and pulse", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 20, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> sent;
    const auto drain = [&](std::int64_t now) { while (port->dispatch(now, [&](auto p) { sent.push_back(p); })) {} };
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, 0, 128, 0, 0, 0, plan.frames, true, 0, 1);
    routing.finish();
    port->dispatch(0, [&](auto p) { sent.push_back(p); });
    REQUIRE(port->next_clock_deadline());
    const auto first = *port->next_clock_deadline();
    routing.begin(nullptr, 1005667, 128, 48000, true);
    routing.finish();
    routing.begin(table.get(), 1008334, 128, 48000, true);
    routing.render(plan, 256, 128, 0, 0, 0, plan.frames, false, 0, 1);
    routing.finish();
    REQUIRE(port->next_clock_deadline());
    CHECK(*port->next_clock_deadline() - first == 3000);
    for (std::uint64_t frame = 384; frame < 896; frame += 128) {
        routing.begin(table.get(), 1003000 + frame * 1000000 / 48000, 128, 48000, true);
        routing.render(plan, frame, 128, 0, 0, 0, plan.frames, false, 0, 1);
        routing.finish();
    }
    routing.begin(nullptr, 1021667, 128, 48000, true);
    routing.finish();
    routing.begin(table.get(), 1024334, 128, 48000, true);
    routing.render(plan, 1024, 128, 0, 0, 0, plan.frames, false, 0, 1);
    routing.finish();
    drain(2000000);
    CHECK(std::ranges::count(sent, MidiPacket{0xfa, 0, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xf8, 0, 0}) == 2);
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 0);
}

TEST_CASE("Closing a real sender stops a running receiver exactly once", "[unit][midi-clock]") {
    using namespace std::chrono_literals;
    std::atomic<unsigned> starts{}, stops{};
    {
        kj::MidiSender sender([&](kj::MidiPacket p) {
            if (p.status == 0xfa) starts.fetch_add(1);
            if (p.status == 0xfc) stops.fetch_add(1);
        });
        REQUIRE(sender.producer().enqueue_clock({0xfa, 0, 0}, 0));
        const auto limit = std::chrono::steady_clock::now() + 2s;
        while (!starts.load() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(1ms);
        REQUIRE(starts.load() == 1);
    }
    CHECK(stops.load() == 1);
}

TEST_CASE("Stop requests survive concurrent clock plan invalidations", "[unit][midi-clock]") {
    kj::MidiOutbox<8> port;
    std::vector<kj::MidiPacket> events;
    const auto drain = [&] { while (port.dispatch(100, [&](auto p) { events.push_back(p); })) {} };
    REQUIRE(port.enqueue_clock({0xfa, 0, 0}, 1));
    drain();
    port.invalidate_clock();
    port.cancel_clock();
    const auto revision = port.invalidate_clock();
    drain();
    CHECK(port.clock_invalidated(revision));
    CHECK(std::ranges::count(events, kj::MidiPacket{0xfc, 0, 0}) == 1);
    REQUIRE(port.enqueue_clock({0xfa, 0, 0}, 2));
    drain();
    port.cancel_clock();
    port.invalidate_clock();
    drain();
    CHECK(std::ranges::count(events, kj::MidiPacket{0xfc, 0, 0}) == 2);
}

TEST_CASE("Entering a short recording loop preserves the running clock phase", "[unit][midi-clock]") {
    using namespace kj;
    const TempoPoint tempo{{1}, {}, 120000};
    const TempoIndex timing({&tempo, 1}, 48000);
    MidiPresentationTime time;
    MidiOutbox<> port;
    MidiClockSchedule schedule;
    std::vector<MidiPacket> sent;
    bool warning{};
    time.observe(1000000, 25, 48000);
    REQUIRE(schedule.block(port, timing, time, 48000, 0, 0, 25, 0, 0, 0, 0, 240000,
                           MidiClockLoop::none, false, warning));
    while (port.dispatch(2000000, [&](auto p) { sent.push_back(p); })) {}
    const auto start = timing.frame({1}).value, end = timing.frame({4}).value, length = end - start;
    for (std::uint64_t pass = 0; pass < 20; ++pass) {
        time.observe(1000000 + (25 + pass * length) * 1000000 / 48000, static_cast<unsigned>(length), 48000);
        REQUIRE(schedule.block(port, timing, time, 48000, 0, start, static_cast<std::size_t>(length), 0,
                               0, 0, start, end, MidiClockLoop::recording, false, warning));
        while (port.dispatch(2000000, [&](auto p) { sent.push_back(p); })) {}
    }
    CHECK(std::ranges::count(sent, MidiPacket{0xfa, 0, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xf8, 0, 0}) == 2);
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 0);
}

TEST_CASE("Clock continues through an audio tail beyond the last project tick", "[unit][midi-clock]") {
    using namespace kj;
    const TempoPoint tempo{{1}, {}, 120000};
    const TempoIndex timing({&tempo, 1}, 48000);
    const auto boundary = timing.frame({max_tick}).value;
    const auto first = boundary - 1000, end = boundary + 48000;
    MidiPresentationTime time;
    MidiClockSchedule schedule;
    MidiOutbox<> port;
    bool warning{}, queued = true;
    std::vector<std::int64_t> pulses;
    for (auto frame = first; frame < end; frame += 128) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(128, end - frame));
        time.observe(1000000 + (frame - first) * 1000000 / 48000, static_cast<unsigned>(count), 48000);
        queued &= schedule.block(port, timing, time, 48000, 0, frame, count, 0, 0, 0, 0, end,
                                 MidiClockLoop::none, false, warning);
        if (frame == first) port.dispatch(0, [](auto) {});
        while (const auto when = port.next_clock_deadline())
            port.dispatch(*when, [&](auto p) { if (p.status == 0xf8) pulses.push_back(*when); });
    }
    CHECK(queued);
    CHECK(warning);
    REQUIRE(pulses.size() == 49);
    for (std::size_t i = 1; i < pulses.size(); ++i)
        CHECK(std::abs((pulses[i] - pulses[i-1]) - 20833) <= 2);
}

TEST_CASE("A pattern shorter than a block keeps its seam in the callback timeline", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 1, {}};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {3}, 75, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 0, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.render(plan, 0, 75, 0, 0, 0, 75, true, 75, 1, MidiClockLoop::pattern, 0);
    routing.render(plan, 0, 53, 75, 0, 0, 75, false, 75, 1, MidiClockLoop::pattern, 0);
    routing.finish();
    std::vector<std::pair<MidiPacket, std::int64_t>> sent;
    port->dispatch(0, [&](auto p) { sent.emplace_back(p, 0); });
    while (const auto when = port->next_clock_deadline())
        port->dispatch(*when, [&](auto p) { sent.emplace_back(p, *when); });
    REQUIRE(sent.size() == 5);
    CHECK(sent[0].first == MidiPacket{0xfa, 0, 0});
    CHECK(sent[1].first == MidiPacket{0xf8, 0, 0});
    CHECK(sent[2].first == MidiPacket{0xfc, 0, 0});
    CHECK(sent[3].first == MidiPacket{0xfa, 0, 0});
    CHECK(sent[4].first == MidiPacket{0xf8, 0, 0});
    CHECK(sent[2].second == sent[3].second);
    CHECK(sent[3].second == sent[4].second);
    CHECK(std::abs(sent[4].second - 1001563) <= 1);
}

TEST_CASE("Muting a track leaves the port clock running", "[unit][midi-clock]") {
    using namespace kj;
    Project song{"Clock", 120000, 2, {{{1}, "A", {}, audio_only_device}}};
    song.tracks[0].midi_output = {"x", "x", 1, 128, 128, 128};
    const TempoPoint tempo{{1}, {}, 120000};
    PlaybackPlan plan{48000, TempoIndex({&tempo, 1}, 48000), {9600}, 240000, {}, {}, {}};
    auto port = std::make_shared<MidiOutbox<>>();
    MidiRouting routing;
    MidiRouting::Connections ports{{"x", {port, 0, true}}};
    auto table = routing.prepare(song, ports, nullptr);
    std::vector<MidiPacket> sent;
    const auto drain = [&] { while (port->dispatch(2000000, [&](auto p) { sent.push_back(p); })) {} };
    routing.begin(table.get(), 1000000, 128, 48000, true);
    routing.live({1}, {0, 60, 100, 1, true});
    routing.render(plan, 0, 128, 0, 0, 0, plan.frames, true, 0, 1);
    routing.finish();
    drain();
    song.tracks[0].mix.mute = true;
    table = routing.prepare(song, ports, table.get());
    drain();
    routing.begin(table.get(), 1020833, 128, 48000, true);
    routing.render(plan, 1000, 128, 0, 0, 0, plan.frames, false, 0, 1);
    routing.finish();
    drain();
    CHECK(std::ranges::count(sent, MidiPacket{0x90, 60, 100}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0x80, 60, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xfa, 0, 0}) == 1);
    CHECK(std::ranges::count(sent, MidiPacket{0xf8, 0, 0}) == 2);
    CHECK(std::ranges::count(sent, MidiPacket{0xfc, 0, 0}) == 0);
}

namespace {
// One clock port behind the real routing, driven like the device callback.
struct ClockRig {
    kj::Project song{"Clock", 120000, 1, {}};
    std::shared_ptr<kj::MidiOutbox<>> port = std::make_shared<kj::MidiOutbox<>>();
    kj::MidiRouting routing;
    kj::MidiRouting::Connections ports{{"x", {port, 0, true}}};
    std::unique_ptr<kj::MidiRouting::Table> table = routing.prepare(song, ports, nullptr);
    std::vector<kj::MidiPacket> sent;
    std::uint64_t elapsed{};

    static kj::PlaybackPlan plan(std::uint64_t frames) {
        static constexpr kj::TempoPoint tempo{{1}, {}, 120000};
        return {48000, kj::TempoIndex({&tempo, 1}, 48000), {9600}, frames, {}, {}, {}};
    }
    void drain(std::uint64_t now) {
        while (port->dispatch(static_cast<std::int64_t>(now), [&](auto p) { sent.push_back(p); })) {}
    }
    void idle(bool ended = false) {
        const auto now = 1000000 + elapsed * 1000000 / 48000;
        routing.begin(table.get(), now, 128, 48000, false, ended);
        routing.finish();
        elapsed += 128;
        drain(now + 2667);
    }
    void block(const kj::PlaybackPlan& source, std::uint64_t frame, std::uint64_t serial = 1, bool restart = false,
               unsigned latency = 0) {
        const auto now = 1000000 + elapsed * 1000000 / 48000;
        routing.begin(table.get(), now, 128, 48000, true);
        if (frame < source.frames)
            routing.render(source, frame, static_cast<std::size_t>(std::min<std::uint64_t>(128, source.frames - frame)),
                           0, 0, latency, source.frames, restart, 0, serial);
        routing.finish();
        elapsed += 128;
        drain(now + 2667);
    }
    auto count(std::uint8_t status) const {
        return std::ranges::count_if(sent, [status](auto p) { return p.status == status; });
    }
};
}

TEST_CASE("Playing again after the song end starts the clock again", "[unit][midi-clock]") {
    ClockRig rig;
    const auto plan = ClockRig::plan(2100);
    for (int pass = 1; pass <= 2; ++pass) {
        for (std::uint64_t frame = 0; frame < plan.frames; frame += 128) rig.block(plan, frame, 1, frame == 0);
        rig.idle(true);
        CHECK(rig.count(0xfa) == pass);
        CHECK(rig.count(0xf8) == 3 * pass);
        CHECK(rig.count(0xfc) == pass);
    }
}

TEST_CASE("An edit that moves the song end before the playhead still stops the receiver", "[unit][midi-clock]") {
    ClockRig rig;
    const auto plan = ClockRig::plan(240000);
    for (std::uint64_t frame = 0; frame < 2560; frame += 128) rig.block(plan, frame, 1, frame == 0);
    CHECK(rig.count(0xfc) == 0);
    for (int i = 0; i < 3; ++i) rig.idle(true);
    CHECK(rig.count(0xfc) == 1);
}

TEST_CASE("An edit before the first pulse leaves the device keeps Start and that pulse", "[unit][midi-clock]") {
    ClockRig rig;
    const auto plan = ClockRig::plan(240000);
    for (std::uint64_t frame = 0; frame < 4096; frame += 128)
        rig.block(plan, frame, frame < 256 ? 1 : 2, frame == 0, 960);
    CHECK(rig.count(0xf2) == 0);
    REQUIRE(rig.sent.size() >= 2);
    CHECK(rig.sent[0] == kj::MidiPacket{0xfa, 0, 0});
    CHECK(rig.sent[1] == kj::MidiPacket{0xf8, 0, 0});
    CHECK(rig.count(0xfa) == 1);
    CHECK(rig.count(0xf8) == 4); // Ticks 0, 40, 80 and 120 sound before frame 4096 minus the latency.
    CHECK(rig.count(0xfc) == 0);
}

TEST_CASE("A block that an edit replaced keeps the clock running", "[unit][midi-clock]") {
    ClockRig rig;
    const auto plan = ClockRig::plan(240000);
    for (std::uint64_t frame = 0; frame < 4096; frame += 128) {
        rig.block(plan, frame, frame < 1024 ? 1 : 2, frame == 0);
        if (frame == 1024) rig.routing.cancel_notes();
    }
    CHECK(rig.count(0xfa) == 1);
    CHECK(rig.count(0xfb) == 0);
    CHECK(rig.count(0xfc) == 0);
    CHECK(rig.count(0xf8) == 5);
}
