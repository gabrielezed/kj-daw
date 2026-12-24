// ADR-065: knobs of an instrument that is edited in place are heard while they move.
#include "workspace/Workspace.hpp"

#include <cmath>
#include <iostream>
#include <thread>

namespace kj::ui {
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Type>
Type* control(juce::Component& parent, const juce::String& name) {
    for (auto* child : parent.getChildren()) {
        if (auto* candidate = dynamic_cast<Type*>(child); candidate && candidate->getTitle() == name) return candidate;
        if (auto* found = control<Type>(*child, name)) return found;
    }
    return nullptr;
}
} // namespace

bool Workspace::verify_instrument(const juce::File& folder) {
    try {
        require(folder.createDirectory().wasOk(), "Cannot create the instrument verification folder");
        setSize(1280, 800);
        if (state.view.project->tracks.empty()) state.commit({AddTrack{"Synth"}});
        const auto track = state.view.project->tracks.front().id;
        const std::string type = "kj.wave-synth";
        state.commit({AssignInstrument{track, type}, SetDeviceParameter{track, "amp-sustain", 100.0}});
        if (state.view.project->tracks.front().clips.empty()) state.commit({AddClip{track, "Part", {}, {9'600}}});
        const auto clip = state.view.project->tracks.front().clips.front().id;
        state.commit({AddNote{clip, {{}, {state.view.project->sources.front().length.value}, 48, 100}}});
        show_instrument(track);

        constexpr std::size_t block = 200;
        std::array<float, block> left{}, right{};
        transport.verify_device(48'000, block);
        const auto ready = [&] {
            for (int i = 0; i < 5'000 && !transport.plan_ready(); ++i) {
                transport.update(state.view.project);
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            require(transport.plan_ready(), "The instrument was not prepared");
        };
        // The level of the last of `blocks` callbacks, and the longest silence.
        float level{};
        const auto play = [&](int blocks) {
            for (int i = 0; i < blocks; ++i) {
                transport.verify_callback(left, right);
                float sum = 0;
                for (const auto sample : left) sum += sample * sample;
                require(sum > 0, "The held note stopped");
                level = i < blocks - 50 ? 0 : level + sum;
            }
            return level;
        };
        ready();
        require(transport.start_playback() == TransportError::none, "Playback did not start");
        transport.verify_callback(left, right);

        auto* cutoff = control<DeviceKnob>(instrument_editor, "Filter Cutoff");
        auto* release = control<DeviceKnob>(instrument_editor, "Amp Release");
        require(cutoff && release, "The instrument has no cutoff or release knob");
        const auto open = play(60);
        const auto revision = state.view.revision;
        const auto schedules = transport.schedule_count();
        const auto drag = [&](double value) {
            cutoff->onDragStart();
            cutoff->setValue(value * 2, juce::sendNotificationSync);
            cutoff->setValue(value, juce::sendNotificationSync);
        };

        drag(150);
        const auto dragged = play(60);
        require(dragged < open * 0.8f && state.view.revision == revision, "A knob drag was not heard before its release");
        cutoff->onDragEnd();
        ready();
        const auto value = [&] { return std::get<double>(*device_value(state.devices.effective(state.view.project->tracks.front().instrument), "filter-cutoff")); };
        require(state.view.revision == revision + 1 && value() == 150.0, "A knob drag did not make one revision");
        require(std::abs(play(60) - dragged) < dragged * 0.05f, "Releasing the knob changed the sound");

        dispatch(undo);
        ready();
        require(std::abs(play(60) - open) < open * 0.05f, "Undo of a knob drag was not heard");

        drag(150);
        play(20);
        require(cutoff->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)), "Escape did not cancel the knob drag");
        require(std::abs(play(60) - open) < open * 0.05f, "Escape did not bring the sound back");
        cutoff->setValue(90, juce::sendNotificationSync); // The mouse can still move before its release.
        cutoff->onDragEnd();
        require(state.view.revision == revision + 2 && value() != 90.0 && cutoff->getValue() == value(), "A cancelled knob drag changed the project");

        // A drag that began on an older revision is rejected, and the committed sound returns.
        drag(150);
        play(20);
        state.commit({SetDeviceParameter{track, "filter-cutoff", 9'000.0}});
        ready();
        drag(150);
        state.commit({SetDeviceParameter{track, "filter-cutoff", 20'000.0}});
        cutoff->onDragEnd();
        ready();
        require(value() == 20'000.0 && std::abs(play(60) - open) < open * 0.05f, "A rejected knob drag was still heard");
        require(transport.schedule_count() == schedules && transport.domain().peak() == 1, "A knob drag restarted the instrument");

        // The menu of an offered operation applies a choice in one undo step and names the sound until it is edited.
        auto* patches = control<juce::ComboBox>(instrument_editor, "Load Patch");
        require(patches && patches->getNumItems() == 16 && patches->getSelectedId() == 0 && !patches->getBounds().isEmpty(),
                "The instrument has no patch menu");
        const auto plain = state.view.project->tracks.front().instrument;
        const auto first = state.view.revision;
        patches->setSelectedId(10, juce::sendNotificationSync);
        const auto parameters = state.devices.find(type)->parameters.size();
        require(state.view.revision == first + 1 && state.view.project->tracks.front().instrument.parameters.size() == parameters &&
                patches->getSelectedId() == 10, "Choosing a patch did not load it in one step");
        const auto shot = instrument_editor.createComponentSnapshot(instrument_editor.getLocalBounds(), true, 1.5f);
        const auto file = folder.getChildFile("instrument-patch.png");
        file.deleteFile();
        juce::FileOutputStream stream(file);
        require(stream.openedOk() && juce::PNGImageFormat().writeImageToStream(shot, stream), "Cannot capture the instrument");
        state.commit({SetDeviceParameter{track, "tune", 5.0}});
        instrument_editor.refresh(); // The verification window is not on screen, so changes do not refresh it.
        require(patches->getSelectedId() == 0, "An edited patch still showed its name");
        dispatch(undo);
        instrument_editor.refresh();
        require(patches->getSelectedId() == 10, "Undo did not show the patch name again");
        dispatch(undo);
        instrument_editor.refresh();
        require(state.view.project->tracks.front().instrument == plain && patches->getSelectedId() == 0, "Undo did not restore the sound");
        ready();
        play(60);
        const auto settled = transport.schedule_count();

        // Closing the panel during a drag commits nothing.
        const auto before = state.view.revision;
        drag(150);
        play(20);
        close_properties();
        timerCallback();
        require(state.view.revision == before && std::abs(play(60) - open) < open * 0.05f, "Closing the panel kept an uncommitted value");
        require(transport.schedule_count() == settled, "A knob drag restarted the instrument");
        transport.stop();
        std::cout << "PASS live instrument knobs\n";
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL live instrument knobs: " << error.what() << '\n';
        return false;
    }
}
} // namespace kj::ui
