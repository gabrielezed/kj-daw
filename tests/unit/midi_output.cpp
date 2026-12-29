#include <kj/midi_output.hpp>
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
