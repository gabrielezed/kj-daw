// Synthetic port and callback. No hardware, audio output, processor or project.
#include <kj/live_monitor.hpp>
#include <iostream>
#include <thread>

namespace {
using namespace kj;
using Clock = std::chrono::steady_clock;

std::uint64_t stamp() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now().time_since_epoch()).count());
}

bool measure(unsigned rate, unsigned frames) {
    auto bus = std::make_unique<LiveInputs>();
    MidiReceiver receiver;
    receiver.route(bus->queues[1], {}, "x", true);
    LivePerformance live;
    constexpr unsigned events = 300;
    std::array<std::uint64_t, events> arrivals{};
    std::array<double, events> samples{};
    const auto start = Clock::now() + std::chrono::milliseconds(10);
    std::jthread producer([&] {
        for (unsigned i = 0; i < events; ++i) {
            std::this_thread::sleep_until(start + std::chrono::microseconds(i * 13171));
            const std::uint8_t bytes[]{0x90, 60, static_cast<std::uint8_t>(i % 2 ? 0 : 100)};
            arrivals[i] = stamp();
            if (!receiver.receive(bus->queues[1], bytes, arrivals[i])) return;
        }
    });
    unsigned received{};
    for (unsigned k = 0; received < events && k < 5 * rate / frames; ++k) {
        std::this_thread::sleep_until(start + std::chrono::nanoseconds(std::uint64_t{k} * frames * 1000000000 / rate));
        const auto now = stamp();
        for (auto event : live.collect(*bus, now, rate, frames)) {
            if (event.kind != ProcessorEventKind::note) continue;
            // Each queue publication also publishes its arrival time.
            samples[received] = static_cast<double>(now - arrivals[received]) / 1000 + event.offset * 1000.0 / rate;
            ++received;
        }
    }
    if (received != events || live.held()) return false;
    std::ranges::sort(samples);
    std::cout << rate << ' ' << frames << ' ' << received << ' ' << samples.front() << ' ' << samples[150]
              << ' ' << samples[297] << ' ' << samples.back() << '\n';
    return true;
}
}

int main() {
    std::cout << "Hz frames events min_ms median_ms p99_ms max_ms\n";
    for (unsigned rate : {44100u, 48000u})
        for (unsigned frames : {128u, 512u})
            if (!measure(rate, frames)) return 1;
}
