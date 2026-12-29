// ADR-123: a held note of a real plug-in across an edit and across another version of the song, in real time.
#include "transport/Transport.hpp"

#include <kj/session.hpp>

#include <chrono>
#include <cmath>
#include <functional>
#include <thread>

using namespace kj;

// Returns one line for each case. Throws when a held note falls silent and `strict` is set.
juce::String verify_plugin_switch(const DeviceCatalog& catalog, const DeviceState& instrument, bool strict) {
    using Clock = std::chrono::steady_clock;
    constexpr unsigned rate = 48'000;
    constexpr std::size_t block = 1'024;
    constexpr std::size_t blocks = 3 * rate / block, at = blocks / 3;
    const TrackId track{1};
    const auto song = [&](unsigned milli_bpm, bool later) {
        Project project{"Switch", milli_bpm, 100, {{track, "Plug-in", {{{2}, "Part", {}, {30'720}, {1}}}}}, {{{1}, "Part", {30'720}, {}}}, 2};
        project.sources.front().notes.push_back({{3}, {{0}, {15'360}, 48, 100}});
        if (later) project.sources.front().notes.push_back({{4}, {{20'000}, {100}, 60, 100}});
        project.tracks.front().instrument = instrument;
        return project;
    };
    juce::String report;
    const auto run = [&](const char* name, const std::function<void(Session&, Snapshot&, ui::Transport&)>& change) {
        Session session(song(120'000, false), catalog);
        auto state = session.snapshot();
        ui::Transport transport(catalog);
        transport.verify_device(rate, block);
        const auto began = Clock::now();
        while (!transport.plan_ready()) {
            transport.update(state.project);
            if (transport.playback_failed() || Clock::now() - began > std::chrono::seconds(30))
                throw Error(ErrorCode::invalid, "The plug-in did not start for the switch test");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto started = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
        if (transport.start_playback() != TransportError::none) throw Error(ErrorCode::invalid, "Playback did not start");
        std::vector<float> stream(blocks * block);
        std::atomic<std::size_t> done{};
        double longest_callback = 0;
        std::thread audio([&] {
            std::array<float, block> left{}, right{};
            const auto first = Clock::now();
            for (std::size_t i = 0; i < blocks; ++i) {
                std::this_thread::sleep_until(first + std::chrono::nanoseconds(static_cast<std::int64_t>(i * block) * 1'000'000'000 / rate));
                const auto entered = Clock::now();
                transport.verify_callback(left, right);
                longest_callback = std::max(longest_callback, std::chrono::duration<double, std::milli>(Clock::now() - entered).count());
                for (std::size_t k = 0; k < block; ++k) stream[i * block + k] = std::max(std::abs(left[k]), std::abs(right[k]));
                done.store(i + 1);
            }
        });
        bool changed = false;
        std::size_t asked = 0, ready = 0;
        while (done.load() < blocks) {
            if (!changed && done.load() >= at) {
                changed = true;
                asked = done.load();
                change(session, state, transport);
            }
            transport.update(state.project);
            if (changed && !ready && transport.plan_ready()) ready = done.load();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        audio.join();
        const bool running = transport.running() && !transport.playback_failed();
        transport.begin_shutdown();
        for (int i = 0; i < 5'000 && !transport.drained(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // Silence from the change on. The start of a plug-in may fade in.
        std::size_t zeros = 0, silence = 0;
        for (auto i = asked * block; i < stream.size(); ++i) {
            zeros = stream[i] < 1e-5f ? zeros + 1 : 0;
            silence = std::max(silence, zeros);
        }
        const auto ms = [&](std::size_t frames) { return juce::String(1000.0 * static_cast<double>(frames) / rate, 0); };
        report += juce::String("Switch, ") + name + ": plug-in started in " + juce::String(started, 0) + " ms, version ready after " +
                  ms((ready - std::min(ready, asked)) * block) + " ms, longest silence " + ms(silence) + " ms, longest callback " +
                  juce::String(longest_callback, 2) + " ms\n";
        if (!running) throw Error(ErrorCode::invalid, "Playback stopped during the switch");
        // One missed block on a busy machine is not a lost note.
        if (strict && (!ready || silence > rate / 10))
            throw Error(ErrorCode::invalid, (report + "The held note fell silent").toStdString());
    };
    const auto version = [&](unsigned milli_bpm) {
        return [&, milli_bpm](Session& session, Snapshot& state, ui::Transport& transport) {
            transport.expect_version();
            state = session.replace(state.revision, song(milli_bpm, true), {}, "Variant").state;
        };
    };
    run("a later note", [&](Session& session, Snapshot& state, ui::Transport&) {
        state = session.commit(state.revision, std::array<Command, 1>{AddNote{ClipId{2}, {{20'000}, {100}, 60, 100}}}).state;
    });
    run("a version with the same tempo", version(120'000));
    run("a version with another tempo", version(100'000));
    return report;
}
