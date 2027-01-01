// ENGINE-001 phase 2 stage 4: live multicore playback, settings, lifecycle and device measurements.
#include "workspace/Workspace.hpp"
#include "workspace/AudioSettings.hpp"

#include <kj/composition.hpp>
#include <kj/project.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace kj::ui {
namespace {

using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

Project multicore_project(const DeviceCatalog& devices, int tracks, Tick note_length, Tick clip_length, bool inserts = false) {
    std::uint64_t next_id = 3;
    Project project{"Live Multicore", 120'000, 1, {}};
    MidiSource source;
    source.id = SourceId{1};
    source.name = "Chord";
    source.length = note_length;
    for (int pitch = 0; pitch < 4; ++pitch) {
        Note note;
        note.id = NoteId{next_id++};
        note.data = {Tick{0}, note_length, 48u + static_cast<unsigned>(pitch * 5), 100};
        source.notes.push_back(note);
    }
    project.sources.push_back(std::move(source));
    project.next_source_id = 2;
    for (int i = 0; i < tracks; ++i) {
        Track track;
        track.id = TrackId{next_id++};
        track.name = "Track " + std::to_string(i + 1);
        track.instrument = devices.defaults("kj.poly-synth");
        track.clips.push_back(MidiClip{ClipId{next_id++}, "Clip", {0}, clip_length, {1}});
        if (inserts && i % 2 == 0) {
            Insert drive;
            drive.id = SlotId{next_id++};
            drive.type = "kj.drive";
            drive.value = 600;
            track.inserts.push_back(drive);
            Insert filter;
            filter.id = SlotId{next_id++};
            filter.type = "kj.filter";
            filter.state = devices.effect_defaults("kj.filter");
            track.inserts.push_back(filter);
        }
        project.tracks.push_back(std::move(track));
    }
    project.next_id = next_id;
    validate(project);
    return project;
}

void settle(Transport& transport, const std::shared_ptr<const Project>& project) {
    for (int attempt = 0; attempt < 20'000; ++attempt) {
        transport.update(project);
        if (transport.plan_ready()) return;
        if (transport.playback_failed()) throw std::runtime_error("Playback plan failed: " + transport.error().toStdString());
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error("Playback plan did not become ready");
}

void run_blocks(Transport& transport, std::span<float> left, std::span<float> right, int blocks) {
    for (int i = 0; i < blocks; ++i) transport.verify_callback(left, right);
}

std::string multicore_line(const char* tag, unsigned requestedBlock, const Transport::DeviceStatus& device,
                           const Transport::CallbackProfile& profile, std::uint64_t scheduled, std::uint64_t serial,
                           std::uint64_t fallbacks, std::uint64_t helpers, std::uint64_t callers, unsigned priorityFailures) {
    return std::string(tag) + " requestedBlock=" + std::to_string(requestedBlock) +
        " block=" + std::to_string(device.block) + " rate=" + std::to_string(device.rate) +
        " blocks=" + std::to_string(profile.count) + " p50=" + std::to_string(profile.p50Micros) +
        " p99=" + std::to_string(profile.p99Micros) + " max=" + std::to_string(profile.maxMicros) +
        " late=" + std::to_string(profile.lateBlocks) + " scheduled=" + std::to_string(scheduled) +
        " serial=" + std::to_string(serial) + " fallbacks=" + std::to_string(fallbacks) +
        " helpers=" + std::to_string(helpers) + " callers=" + std::to_string(callers) +
        " priorityFailures=" + std::to_string(priorityFailures);
}

} // namespace

int Workspace::verify_multicore(const juce::File& folder) {
    const auto log_file = folder.getChildFile("multicore.txt");
    try {
        if (folder.exists()) folder.deleteRecursively();
        require(folder.createDirectory().wasOk(), "Cannot create multicore verification directory");

        // The setting belongs to the computer, defaults off, and lives in Audio settings.
        juce::PropertiesFile prefs(folder.getChildFile("multicore.settings"), juce::PropertiesFile::Options{});
        {
            const auto host = std::make_unique<Workspace>(state.devices, &prefs, true);
            require(!host->transport.multicore_enabled(), "Multicore playback did not default off");
            const auto initial_status = host->transport.multicore_status();
            require(!initial_status.enabled && initial_status.workers == 0 && initial_status.scheduledBlocks == 0,
                    "Default scheduler status is not off");
            host->set_multicore_playback(true);
            require(host->transport.multicore_enabled(), "The preference did not enable multicore playback");
            require(prefs.getBoolValue("multicorePlayback"), "The preference was not saved");
            host->set_multicore_playback(false);
            require(!host->transport.multicore_enabled() && !prefs.getBoolValue("multicorePlayback"),
                    "The preference did not disable multicore playback");
        }
        {
            const auto appearance = std::make_unique<Theme>();
            const auto transport_owner = std::make_unique<Transport>(state.devices, true);
            auto& settings_transport = *transport_owner;
            bool changed = false;
            const auto page_owner = std::make_unique<AudioSettings>(*appearance, settings_transport, [] {}, [] {},
                [&] { return settings_transport.multicore_enabled(); },
                [&](bool value) { changed = true; settings_transport.set_multicore_enabled(value); });
            auto& page = *page_owner;
            const auto entry = std::ranges::find_if(page.entries, [](const SettingsSection::Entry& item) {
                return item.name == "Play the mix on several cores";
            });
            require(entry != page.entries.end() && entry->controls.size() == 1, "Audio settings lack the multicore switch");
            auto* button = dynamic_cast<juce::Button*>(entry->controls.front());
            require(button && !button->getToggleState(), "The multicore switch is not off at first");
            button->setToggleState(true, juce::dontSendNotification);
            if (button->onClick) button->onClick();
            require(changed && settings_transport.multicore_enabled(), "The multicore switch did not enable the scheduler");
            const auto enabled_status = settings_transport.multicore_status();
            require(enabled_status.enabled && enabled_status.workers >= 1, "Enabled scheduler reports no workers");
            button->setToggleState(false, juce::dontSendNotification);
            if (button->onClick) button->onClick();
            require(!settings_transport.multicore_enabled(), "The multicore switch did not disable the scheduler");
            settings_transport.set_multicore_enabled(true);
            page.restore();
            require(!settings_transport.multicore_enabled(), "Restore Defaults left multicore playback on");
        }
        {
            prefs.setValue("multicorePlayback", true);
            prefs.saveIfNeeded();
            const auto restored = std::make_unique<Workspace>(state.devices, &prefs, true);
            require(restored->transport.multicore_enabled(), "A saved multicore preference was not restored");
            restored->set_multicore_playback(false);
            require(!prefs.getBoolValue("multicorePlayback"), "Turning the saved preference off failed");
        }

        // Fake-device lifecycle: play, seek, edit, undo, setting changes, rate/device changes and close under load.
        const auto engine_owner = std::make_unique<Workspace>(state.devices, nullptr, true);
        auto& engine = *engine_owner;
        const auto project = std::make_shared<const Project>(multicore_project(state.devices, 4, Tick{7680}, Tick{7680}));
        engine.state.replace(*project);
        const auto active = engine.state.view.project;
        engine.transport.set_multicore_enabled(true);
        engine.transport.verify_device(48'000, 128);
        settle(engine.transport, active);
        require(engine.transport.start_playback() == TransportError::none, "Live multicore playback did not start");
        std::array<float, 512> left{}, right{};
        run_blocks(engine.transport, std::span(left).first(128), std::span(right).first(128), 240);
        auto multicore_now = engine.transport.multicore_status();
        require(multicore_now.scheduledBlocks > 0, "The live callback never used the scheduler");
        require(engine.transport.position().value > 0, "Live multicore playback did not advance");
        require(engine.transport.observed_playback_peak() > 0.001f, "Live multicore playback was silent");
        require(multicore_now.callerNodes + multicore_now.helperNodes > 0, "The scheduler counted no nodes");

        engine.transport.seek({1920});
        const auto scheduled_before_seek = multicore_now.scheduledBlocks;
        run_blocks(engine.transport, std::span(left).first(128), std::span(right).first(128), 30);
        multicore_now = engine.transport.multicore_status();
        require(engine.transport.position().value >= 1920 && multicore_now.scheduledBlocks > scheduled_before_seek,
                "Seek did not keep scheduled playback");

        const auto track = active->tracks.front().id;
        engine.state.commit({SetTrackGain{track, -600}});
        const auto edited = engine.state.view.project;
        settle(engine.transport, edited);
        run_blocks(engine.transport, std::span(left).first(128), std::span(right).first(128), 30);
        require(engine.transport.running(), "An edit stopped live multicore playback");
        engine.state.history(false);
        const auto undone = engine.state.view.project;
        require(undone != edited, "Undo did not restore the track gain");
        settle(engine.transport, undone);
        run_blocks(engine.transport, std::span(left).first(128), std::span(right).first(128), 30);
        require(engine.transport.running(), "Undo stopped live multicore playback");

        const auto before_serial = engine.transport.multicore_status();
        engine.transport.set_multicore_enabled(false);
        settle(engine.transport, undone);
        run_blocks(engine.transport, std::span(left).first(128), std::span(right).first(128), 20);
        const auto serial = engine.transport.multicore_status();
        require(!serial.enabled && serial.serialBlocks > before_serial.serialBlocks, "Disabling multicore did not use serial playback");
        engine.transport.set_multicore_enabled(true);
        settle(engine.transport, undone);
        run_blocks(engine.transport, std::span(left).first(128), std::span(right).first(128), 20);
        const auto parallel_again = engine.transport.multicore_status();
        require(parallel_again.enabled && parallel_again.scheduledBlocks > serial.scheduledBlocks,
                "Re-enabling multicore did not resume scheduled playback");

        engine.transport.verify_device_stop();
        engine.transport.verify_device(44'100, 64);
        settle(engine.transport, undone);
        require(engine.transport.start_playback() == TransportError::none, "Playback did not start at 44.1 kHz");
        const auto before_rate = engine.transport.multicore_status();
        run_blocks(engine.transport, std::span(left).first(64), std::span(right).first(64), 80);
        const auto rate_status = engine.transport.device_status();
        require(rate_status.rate == 44'100 && rate_status.block == 64, "The changed device rate or block was not published");
        require(engine.transport.multicore_status().scheduledBlocks > before_rate.scheduledBlocks,
                "Scheduled playback did not continue at 44.1 kHz");

        engine.transport.verify_device_stop();
        engine.transport.verify_device(48'000, 480);
        settle(engine.transport, undone);
        require(engine.transport.start_playback() == TransportError::none, "Playback did not start at 480 frames");
        run_blocks(engine.transport, std::span(left).first(480), std::span(right).first(480), 40);
        require(engine.transport.device_status().block == 480, "The 480-frame device block was not published");
        require(engine.transport.position().value > 0, "Playback at 480 frames did not advance");

        engine.transport.verify_device_stop();
        engine.transport.verify_device(48'000, 128);
        settle(engine.transport, undone);
        require(engine.transport.start_playback() == TransportError::none, "Playback did not start for the close test");
        std::jthread audio([&] {
            std::array<float, 128> l{}, r{};
            for (int i = 0; i < 150; ++i) {
                engine.transport.verify_callback(l, r);
                std::this_thread::sleep_for(300us);
            }
        });
        for (int i = 0; i < 20; ++i) {
            engine.state.commit({SetTrackGain{track, i % 2 == 0 ? -300 : -600}});
            const auto snapshot = engine.state.view.project;
            engine.transport.update(snapshot);
            if (i % 5 == 0) {
                engine.transport.set_multicore_enabled(i % 10 == 0);
                engine.transport.update(snapshot);
            }
            std::this_thread::sleep_for(2ms);
        }
        audio.join();
        engine.transport.set_multicore_enabled(true);
        engine.transport.update(engine.state.view.project);
        settle(engine.transport, engine.state.view.project);
        run_blocks(engine.transport, std::span(left).first(128), std::span(right).first(128), 40);
        engine.transport.begin_shutdown();
        for (int i = 0; i < 5'000 && !engine.transport.drained(); ++i) std::this_thread::sleep_for(1ms);
        require(!engine.transport.multicore_enabled(), "Shutdown left the multicore pool enabled");
        require(engine.transport.drained(), "Transport did not drain after closing under load");

        log_file.replaceWithText("PASS: multicore playback defaults off and is configurable in Audio settings; "
            "fake-device live playback stayed scheduled and running through seek, edit, undo, setting changes, "
            "44.1 kHz / 48 kHz and 64 / 128 / 480-frame device changes, concurrent edits and close under load.");
        return 0;
    } catch (const std::exception& error) {
        log_file.replaceWithText(juce::String("FAIL: ") + error.what());
        return 1;
    }
}

int Workspace::verify_multicore_device(const juce::File& folder, double secondsPerCase, double enduranceMinutes) {
    if (!folder.createDirectory().wasOk() && !folder.isDirectory()) return 1;
    const auto log_file = folder.getChildFile("multicore-device.txt");
    std::ostringstream report;
    try {
        const auto project = std::make_shared<const Project>(
            multicore_project(state.devices, 16, Tick{5'760'000}, Tick{5'760'000}, true));
        const auto output_owner = std::make_unique<Transport>(state.devices, true);
        auto& output = *output_owner;
        if (!output.open()) {
            log_file.replaceWithText("BLOCKED: " + output.error());
            return 2;
        }
        report << "device " << output.device_text().toStdString() << "\n";
        struct DeviceTypeInfo { juce::String name; std::vector<int> blocks; };
        juce::StringArray typeNames;
        for (auto* type : output.manager.getAvailableDeviceTypes()) typeNames.add(type->getTypeName());
        std::vector<DeviceTypeInfo> types;
        output.manager.closeAudioDevice();
        for (const auto& name : typeNames) {
            output.manager.setCurrentAudioDeviceType(name, false);
            if (!output.open()) continue;
            auto* active = output.manager.getCurrentAudioDevice();
            if (!active) continue;
            DeviceTypeInfo info{name, {}};
            for (const auto value : active->getAvailableBufferSizes()) info.blocks.push_back(value);
            types.push_back(std::move(info));
            output.manager.closeAudioDevice();
        }
        report << "types=";
        for (const auto& info : types) {
            report << info.name.toStdString() << "(";
            for (std::size_t i = 0; i < info.blocks.size(); ++i) report << (i ? "," : "") << info.blocks[i];
            report << ") ";
        }
        report << "\n";
        const DeviceTypeInfo* preferred = nullptr;
        for (const auto& info : types) {
            if (std::ranges::all_of(std::array{64, 128, 256, 480}, [&](int block) {
                    return std::ranges::find(info.blocks, block) != info.blocks.end();
                })) {
                preferred = &info;
                break;
            }
        }
        const auto seconds = std::max(1.0, secondsPerCase);
        for (const unsigned requested : {64u, 128u, 256u, 480u}) {
            const DeviceTypeInfo* chosen = preferred;
            if (!chosen)
                for (const auto& info : types)
                    if (std::ranges::find(info.blocks, static_cast<int>(requested)) != info.blocks.end()) {
                        chosen = &info;
                        break;
                    }
            if (!chosen) {
                report << "requestedBlock=" << requested << " error=unsupportedByDevice\n";
                continue;
            }
            if (output.manager.getCurrentAudioDeviceType() != chosen->name || !output.manager.getCurrentAudioDevice()) {
                output.pause();
                output.stop();
                output.manager.closeAudioDevice();
                output.manager.setCurrentAudioDeviceType(chosen->name, false);
                if (!output.open()) {
                    report << "requestedBlock=" << requested << " error=" << output.error().toStdString() << "\n";
                    continue;
                }
            }
            output.pause();
            output.stop();
            auto setup = output.manager.getAudioDeviceSetup();
            setup.sampleRate = 48'000.0;
            setup.bufferSize = static_cast<int>(requested);
            auto error = output.manager.setAudioDeviceSetup(setup, true);
            if (error.isNotEmpty()) {
                setup = output.manager.getAudioDeviceSetup();
                setup.bufferSize = static_cast<int>(requested);
                error = output.manager.setAudioDeviceSetup(setup, true);
            }
            if (error.isNotEmpty()) {
                report << "requestedBlock=" << requested << " error=" << error.toStdString() << "\n";
                continue;
            }
            settle(output, project);
            for (const bool parallel : {false, true}) {
                output.reset_profile();
                output.set_multicore_enabled(parallel);
                settle(output, project);
                const auto before = output.multicore_status();
                require(output.start_playback() == TransportError::none, "Playback did not start for a device case");
                const auto started = std::chrono::steady_clock::now();
                while (std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() < seconds)
                    std::this_thread::sleep_for(10ms);
                output.pause();
                std::this_thread::sleep_for(60ms);
                const auto profile = output.callback_profile();
                const auto after = output.multicore_status();
                const auto device = output.device_status();
                report << output.manager.getCurrentAudioDeviceType().toStdString() << " "
                       << multicore_line(parallel ? "parallel" : "serial", requested, device, profile,
                    after.scheduledBlocks - before.scheduledBlocks, after.serialBlocks - before.serialBlocks,
                    after.deadlineFallbacks - before.deadlineFallbacks, after.helperNodes - before.helperNodes,
                    after.callerNodes - before.callerNodes, after.priorityFailures) << "\n";
                output.stop();
            }
        }
        if (enduranceMinutes > 0) {
            // Close the table device before opening the endurance workspace's device.
            output.pause();
            output.stop();
            output.begin_shutdown();
            for (int i = 0; i < 5'000 && !output.drained(); ++i) std::this_thread::sleep_for(1ms);

            const auto engine_owner = std::make_unique<Workspace>(state.devices, nullptr, true);
            auto& engine = *engine_owner;
            auto& endurance = engine.transport;
            endurance.manager.closeAudioDevice();
            if (preferred) endurance.manager.setCurrentAudioDeviceType(preferred->name, false);
            require(endurance.open(), "Endurance device did not open");
            {
                auto setup = endurance.manager.getAudioDeviceSetup();
                setup.sampleRate = 48'000.0;
                setup.bufferSize = 480;
                const auto error = endurance.manager.setAudioDeviceSetup(setup, true);
                require(error.isEmpty(), "Endurance device setup failed");
            }
            engine.state.replace(*project);
            endurance.set_multicore_enabled(true);
            settle(endurance, engine.state.view.project);
            require(endurance.start_playback() == TransportError::none, "Endurance playback did not start");
            const auto started = std::chrono::steady_clock::now();
            const auto total = std::chrono::duration<double>(enduranceMinutes * 60.0);
            const auto end_at = started + std::chrono::duration_cast<std::chrono::steady_clock::duration>(total);
            const auto operation_period = std::chrono::seconds(5);
            auto next_operation = started + operation_period;
            std::uint64_t operations = 0, edits = 0, seeks = 0, undos = 0, versions = 0;
            const auto track = engine.state.view.project->tracks.front().id;
            while (std::chrono::steady_clock::now() < end_at) {
                std::this_thread::sleep_for(250ms);
                if (!endurance.running() || endurance.device_status().failed) {
                    const auto device = endurance.device_status();
                    throw std::runtime_error("Endurance playback stopped at tick " +
                        std::to_string(endurance.position().value) + " of " +
                        std::to_string(endurance.project_extent().value) + " (failed=" +
                        std::to_string(device.failed ? 1 : 0) + ", rate=" + std::to_string(device.rate) +
                        ", operations=" + std::to_string(operations) + ")");
                }
                if (std::chrono::steady_clock::now() < next_operation) continue;
                next_operation += operation_period;
                switch (operations % 4) {
                case 0:
                    engine.state.commit({SetTrackGain{track, -600 - static_cast<int>((operations / 4) % 4) * 100}});
                    ++edits;
                    settle(endurance, engine.state.view.project);
                    break;
                case 1:
                    endurance.seek(Tick{960 * static_cast<std::int64_t>(1 + operations % 4)});
                    ++seeks;
                    break;
                case 2:
                    engine.state.history(false);
                    ++undos;
                    settle(endurance, engine.state.view.project);
                    break;
                default: {
                    auto version = std::make_shared<Project>(*engine.state.view.project);
                    version->tracks.front().mix.gain -= 300;
                    version->tracks.back().mix.gain += 300;
                    validate(*version);
                    endurance.expect_version();
                    endurance.update(version);
                    settle(endurance, version);
                    std::this_thread::sleep_for(100ms);
                    endurance.expect_version();
                    endurance.update(engine.state.view.project);
                    settle(endurance, engine.state.view.project);
                    ++versions;
                    break;
                }
                }
                ++operations;
                require(endurance.running(), "An endurance edit, seek, undo or version change stopped playback");
            }
            endurance.pause();
            std::this_thread::sleep_for(60ms);
            const auto profile = endurance.callback_profile();
            const auto endurance_status = endurance.multicore_status();
            const auto device = endurance.device_status();
            report << "endurance minutes=" << enduranceMinutes << " rate=" << device.rate
                   << " block=" << device.block << " operations=" << operations << " edits=" << edits
                   << " seeks=" << seeks << " undos=" << undos << " versions=" << versions
                   << " profiles=" << profile.count << " p50=" << profile.p50Micros << " p99=" << profile.p99Micros
                   << " max=" << profile.maxMicros << " late=" << profile.lateBlocks
                   << " scheduled=" << endurance_status.scheduledBlocks << " serial=" << endurance_status.serialBlocks
                   << " fallbacks=" << endurance_status.deadlineFallbacks << " helpers=" << endurance_status.helperNodes
                   << " callers=" << endurance_status.callerNodes << " priorityFailures=" << endurance_status.priorityFailures << "\n";
            if (enduranceMinutes * 60.0 >= 20.0)
                require(edits > 0 && seeks > 0 && undos > 0 && versions > 0 && endurance_status.scheduledBlocks > 0,
                        "Endurance run did not exercise edits, seeks, undo and version changes with the scheduler");
            endurance.stop();
            endurance.begin_shutdown();
            for (int i = 0; i < 5'000 && !endurance.drained(); ++i) std::this_thread::sleep_for(1ms);
        }
        output.begin_shutdown();
        for (int i = 0; i < 5'000 && !output.drained(); ++i) std::this_thread::sleep_for(1ms);
        report << "PASS: silent device multicore runs completed.\n";
        log_file.replaceWithText(juce::String::fromUTF8(report.str().c_str()));
        return 0;
    } catch (const std::exception& error) {
        report << "FAIL: " << error.what() << "\n";
        log_file.replaceWithText(juce::String::fromUTF8(report.str().c_str()));
        return 1;
    }
}

} // namespace kj::ui
