// ADR-067 and ADR-068: a dedicated effect panel reaches every parameter, is heard while a knob moves, shows live readings
// and controls what the listener hears without changing the project.
#include "workspace/Workspace.hpp"

#include <cmath>
#include <iostream>
#include <thread>

namespace kj::ui {
namespace {
void require(bool condition, const std::string& message) {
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

bool Workspace::verify_effect_panel(const juce::File& folder) {
    try {
        require(folder.createDirectory().wasOk(), "Cannot create the effect verification folder");
        setSize(1280, 800);
        const std::string type = "kj.compressor";
        if (state.view.project->tracks.empty()) state.commit({AddTrack{"Synth"}});
        const auto track = state.view.project->tracks.front().id;
        state.commit({AssignInstrument{track, "kj.poly-synth"}, AddInsert{track.value, type, 0}});
        if (state.view.project->tracks.front().clips.empty()) state.commit({AddClip{track, "Part", {}, {9'600}}});
        const auto clip = state.view.project->tracks.front().clips.front().id;
        std::vector<Command> notes;
        for (int beat = 0; beat < 20; ++beat) notes.push_back(AddNote{clip, {{beat * 480}, {300}, static_cast<unsigned>(beat % 4 ? 48 : 43), static_cast<unsigned>(beat % 2 ? 70 : 120)}});
        state.commit(notes, state.view.revision);
        const auto slot = state.view.project->tracks.front().inserts.back().id;
        state.commit({SetInsertParameter{track.value, slot, "threshold", -30.0}, SetInsertParameter{track.value, slot, "auto-release", false},
                      SetInsertParameter{track.value, slot, "attack", 0.5}});

        constexpr std::size_t block = 480;
        std::array<float, block> left{}, right{};
        transport.verify_device(48'000, block);
        const auto ready = [&] {
            for (int i = 0; i < 5'000 && !transport.plan_ready(); ++i) {
                transport.update(state.view.project);
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            require(transport.plan_ready(), "The effect was not prepared");
        };
        const auto play = [&](int blocks) {
            float peak = 0;
            for (int i = 0; i < blocks; ++i) {
                transport.verify_callback(left, right);
                for (const auto sample : left) peak = std::max(peak, std::abs(sample));
                show_fx_readings();
            }
            return peak;
        };
        ready();
        require(transport.start_playback() == TransportError::none, "Playback did not start");
        show_fx_editor(track.value, slot);
        require(fx_controls != nullptr, "The effect editor did not open");
        auto& editor = *fx_controls;
        const auto stored = [&](std::string_view parameter) {
            return *device_value(state.devices.effective_effect(find_insert(track.value, slot)->state), parameter);
        };
        require(&editor.getLookAndFeel() == &theme, "The effect editor does not use the theme");
        require(control<juce::Component>(editor, "Compressor panel") != nullptr, "The effect has no dedicated panel");
        for (const auto& parameter : state.devices.processor_effect(type)->parameters) {
            auto* found = control<juce::Component>(editor, juce::String(std::string(parameter.label)));
            require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                        editor.getLocalBounds().contains(editor.getLocalArea(found->getParentComponent(), found->getBounds())),
                    "A parameter has no control: " + std::string(parameter.id));
        }

        // A threshold drag is heard, and its release is one revision.
        const auto quiet = play(100);
        const auto revision = state.view.revision;
        auto* makeup = control<DeviceKnob>(editor, "Makeup Gain");
        require(makeup != nullptr, "The makeup knob is missing");
        makeup->onDragStart();
        makeup->setValue(6, juce::sendNotificationSync);
        play(10);
        const auto dragged = play(100);
        require(dragged > quiet * 1.7f && state.view.revision == revision, "A knob drag was not heard before its release");
        makeup->onDragEnd();
        ready();
        require(state.view.revision == revision + 1 && stored("makeup") == ParameterValue(6.0), "A knob drag did not make one revision");
        dispatch(undo);
        refresh_fx();
        ready();
        require(makeup->getValue() == 0, "Undo did not refresh the panel");

        // The listening lamps change the sound and no project. One is lit at a time, and closing the editor ends them.
        const auto listened = state.view.revision;
        auto* input = control<LampButton>(editor, "Listen to input");
        auto* difference = control<LampButton>(editor, "Listen to difference");
        require(input && difference && !input->getToggleState(), "The listening lamps are missing");
        input->onClick();
        play(10);
        const auto loud = play(100);
        require(input->getToggleState() && loud > quiet * 1.3f, "The input was not heard: " + std::to_string(quiet) + " and " + std::to_string(loud));
        difference->onClick();
        require(difference->getToggleState() && !input->getToggleState(), "Two listening lamps are lit");
        difference->onClick();
        require(!difference->getToggleState() && transport.listening(track.value, slot).empty(), "A lit lamp did not return to the output");
        input->onClick();

        const auto capture = [&](const juce::String& name, float scale, juce::Component& shown) {
            const auto image = shown.createComponentSnapshot(shown.getLocalBounds(), true, scale);
            const auto file = folder.getChildFile(name + ".png");
            file.deleteFile();
            juce::FileOutputStream stream(file);
            require(stream.openedOk() && juce::PNGImageFormat().writeImageToStream(image, stream), "Cannot capture the effect");
        };
        transport.seek({});
        play(170);
        input->onClick();
        auto* limit = control<DeviceKnob>(editor, "Threshold");
        require(limit && limit->getProperties().contains(Theme::modulation_high), "The threshold does not show the key level");
        const auto dark = theme.colors.ink == palette(true).ink;
        theme.apply(false);
        editor.sendLookAndFeelChange();
        capture("compressor-light", 2, editor);
        theme.apply(true);
        editor.sendLookAndFeelChange();
        capture("compressor-dark", 2, editor);
        theme.apply(dark);

        input->onClick();
        close_fx_editor();
        require(transport.listening(track.value, slot).empty() && state.view.revision == listened, "Closing the editor kept a listening control");

        // MIX-005 (#173): the limiter panel on the same sound.
        state.commit({RemoveInsert{track.value, slot}, AddInsert{track.value, "kj.limiter", 0}});
        const auto limiter = state.view.project->tracks.front().inserts.back().id;
        state.commit({SetInsertParameter{track.value, limiter, "gain", 12.0}, SetInsertParameter{track.value, limiter, "ceiling", -3.0}});
        ready();
        show_fx_editor(track.value, limiter);
        require(fx_controls != nullptr, "The limiter editor did not open");
        auto& second = *fx_controls;
        require(control<juce::Component>(second, "Limiter panel") != nullptr, "The limiter has no dedicated panel");
        for (const auto& parameter : state.devices.processor_effect("kj.limiter")->parameters) {
            auto* found = control<juce::Component>(second, juce::String(std::string(parameter.label)));
            require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                        second.getLocalBounds().contains(second.getLocalArea(found->getParentComponent(), found->getBounds())),
                    "A limiter parameter has no control: " + std::string(parameter.id));
        }
        transport.seek({});
        play(20);
        const auto held = play(100);
        const auto top = std::pow(10.0f, -3.0f / 20) / std::sqrt(2.0f); // The pan law takes 3 dB from a centered track.
        require(held <= top && held > top * 0.95f, "The limiter does not hold its ceiling in playback: " + std::to_string(held));
        auto* push = control<DeviceKnob>(second, "Gain");
        const auto pushed = state.view.revision;
        require(push != nullptr, "The gain fader is missing");
        push->onDragStart();
        push->setValue(0, juce::sendNotificationSync);
        play(20);
        const auto soft = play(100);
        require(soft < held * 0.8f && state.view.revision == pushed, "A gain drag was not heard before its release");
        push->onDragEnd();
        ready();
        require(state.view.revision == pushed + 1, "A gain drag did not make one revision");
        dispatch(undo);
        refresh_fx();
        ready();
        auto* removed = control<LampButton>(second, "Listen to difference");
        require(removed && push->getValue() == 12, "Undo did not refresh the limiter panel");
        removed->onClick();
        require(removed->getToggleState(), "The difference lamp did not light");
        removed->onClick();
        require(!removed->getToggleState() && state.view.revision == pushed + 2, "Listening changed the project");
        state.commit({SetInsertParameter{track.value, limiter, "gain", 20.0}});
        refresh_fx();
        ready();
        transport.seek({});
        play(170);
        for (const bool darker : {false, true}) {
            theme.apply(darker);
            second.sendLookAndFeelChange();
            capture(darker ? "limiter-dark" : "limiter-light", 2, second);
        }
        theme.apply(dark);
        close_fx_editor();

        // MIX-008 (#192): the distortion panel, with a drive that follows the sound.
        state.commit({RemoveInsert{track.value, limiter}, AddInsert{track.value, "kj.distortion", 0}});
        const auto distortion = state.view.project->tracks.front().inserts.back().id;
        ready();
        show_fx_editor(track.value, distortion);
        require(fx_controls != nullptr, "The distortion editor did not open");
        auto& third = *fx_controls;
        require(control<juce::Component>(third, "Distortion panel") != nullptr, "The distortion has no dedicated panel");
        for (const auto& parameter : state.devices.processor_effect("kj.distortion")->parameters) {
            auto* found = control<juce::Component>(third, juce::String(std::string(parameter.label)));
            require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                        third.getLocalBounds().contains(third.getLocalArea(found->getParentComponent(), found->getBounds())),
                    "A distortion parameter has no control: " + std::string(parameter.id));
        }
        transport.seek({});
        play(20);
        const auto even = play(100);
        auto* louder = control<DeviceKnob>(third, "Output Level");
        const auto untouched = state.view.revision;
        require(louder != nullptr, "The output knob is missing");
        louder->onDragStart();
        louder->setValue(-12, juce::sendNotificationSync);
        play(20);
        const auto lowered = play(100);
        require(lowered < even * 0.4f && state.view.revision == untouched, "An output drag was not heard before its release");
        louder->onDragEnd();
        ready();
        require(state.view.revision == untouched + 1, "An output drag did not make one revision");
        dispatch(undo);
        refresh_fx();
        ready();
        auto* changed = control<LampButton>(third, "Listen to difference");
        auto* heard_key = control<LampButton>(third, "Listen to key");
        require(changed && heard_key && louder->getValue() == 0, "Undo did not refresh the distortion panel");
        changed->onClick();
        heard_key->onClick();
        require(heard_key->getToggleState() && !changed->getToggleState(), "Two listening lamps of the distortion are lit");
        heard_key->onClick();
        require(!heard_key->getToggleState() && state.view.revision == untouched + 2, "Listening changed the project");
        state.commit({SetInsertParameter{track.value, distortion, "drive", 18.0}, SetInsertParameter{track.value, distortion, "bias", 25.0},
                      SetInsertParameter{track.value, distortion, "low-split", 120.0}, SetInsertParameter{track.value, distortion, "react", 15.0}});
        refresh_fx();
        ready();
        transport.seek({});
        play(170);
        for (const bool darker : {false, true}) {
            theme.apply(darker);
            third.sendLookAndFeelChange();
            capture(darker ? "distortion-dark" : "distortion-light", 2, third);
        }
        theme.apply(dark);
        close_fx_editor();
        transport.stop();
        std::cout << "PASS live effect panel\n";
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL live effect panel: " << error.what() << '\n';
        return false;
    }
}
} // namespace kj::ui
