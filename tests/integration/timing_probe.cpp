#include "../test_devices.hpp"
#include <kj/playback.hpp>
#include <kj/persistence.hpp>

#include <chrono>
#include <iostream>
#include <sstream>

int main() {
    using namespace kj;
    using Clock = std::chrono::steady_clock;
    try {
        unsigned rate{};
        if (!(std::cin >> rate)) return 1;
        std::cin.ignore();
        std::ostringstream records;
        for (std::string line; std::getline(std::cin, line) && !line.empty();) records << line << '\n';
        std::istringstream input(records.str());
        const auto project = read_project(input);
        const auto start = Clock::now();
        const TempoIndex timing(project.tempos, rate);
        const auto prepared = Clock::now();
        const auto plan = prepare_playback(project, rate, kj::test::devices());
        const auto planned = Clock::now();
        std::uint32_t random = 1;
        std::uint64_t total_frames = 0, total_ticks = 0;
        const auto sample_limit = timing.frame({max_tick}).value;
        for (int i = 0; i < 100'000; ++i) {
            random = random * 1'664'525u + 1'013'904'223u;
            total_frames += timing.frame({random % max_tick}).value;
        }
        const auto forward = Clock::now();
        for (int i = 0; i < 100'000; ++i) {
            random = random * 1'664'525u + 1'013'904'223u;
            total_ticks += static_cast<std::uint64_t>(timing.tick({sample_limit * (random >> 16) / 65536}).value);
        }
        const auto inverse = Clock::now();
        const auto micros = [](auto elapsed) { return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count(); };
        std::cerr << "points=" << project.tempos.size() << " rate=" << rate
                  << " prepare_us=" << micros(prepared - start) << " plan_us=" << micros(planned - prepared)
                  << " forward_100k_us=" << micros(forward - planned) << " inverse_100k_us=" << micros(inverse - forward)
                  << " voices=" << plan.voices.size() << " checksum=" << total_frames << '/' << total_ticks << '\n';
        const auto elapsed = TempoIndex::milliseconds(project.tempos);
        for (std::int64_t tick; std::cin >> tick;) {
            const auto frame = timing.frame({tick});
            std::cout << frame.value << ' ' << timing.tick(frame).value << ' '
                      << timing.tick({frame.value ? frame.value - 1 : 0}).value << ' '
                      << elapsed.frame({tick}).value << '\n';
        }
        return std::cin.eof() ? 0 : 1;
    } catch (const Error& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
