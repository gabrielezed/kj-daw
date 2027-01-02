// ADR-067 and ADR-068: a dedicated effect panel reaches every parameter, is heard while a knob moves, shows live readings
// and controls what the listener hears without changing the project.
#include "workspace/Workspace.hpp"

#include <cmath>
#include <iostream>
#include <numbers>
#include <set>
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
// 3 ms for each block of the mix. A callback of 10 ms has two.
class SlowEffect final : public RetainedProcessor {
public:
    ProcessorTiming activate() override { return {}; }
    void reset() noexcept override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float>, std::span<float>) noexcept override {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
        while (std::chrono::steady_clock::now() < until) {}
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};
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

        // MIX-014 (#333): the extended delay panel, its repeat display and every new control.
        state.commit({RemoveInsert{track.value, limiter}, AddInsert{track.value, "kj.delay", 0}});
        const auto delay_slot = state.view.project->tracks.front().inserts.back().id;
        state.commit({SetInsertParameter{track.value, delay_slot, "time", 180.0},
                      SetInsertParameter{track.value, delay_slot, "link", false},
                      SetInsertParameter{track.value, delay_slot, "time-right", 270.0},
                      SetInsertParameter{track.value, delay_slot, "feedback", 55.0},
                      SetInsertParameter{track.value, delay_slot, "ping-pong", true},
                      SetInsertParameter{track.value, delay_slot, "width", 130.0},
                      SetInsertParameter{track.value, delay_slot, "low-cut", 160.0},
                      SetInsertParameter{track.value, delay_slot, "high-cut", 6'000.0},
                      SetInsertParameter{track.value, delay_slot, "mod-depth", 3.0},
                      SetInsertParameter{track.value, delay_slot, "saturation", 35.0},
                      SetInsertParameter{track.value, delay_slot, "ducking", 30.0}});
        ready();
        show_fx_editor(track.value, delay_slot);
        require(fx_controls != nullptr, "The delay editor did not open");
        auto& delay_editor = *fx_controls;
        require(control<juce::Component>(delay_editor, "Delay panel") != nullptr, "The delay has no dedicated panel");
        require(control<juce::Component>(delay_editor, "Delay repeats") != nullptr, "The delay has no repeat display");
        for (const auto& parameter : state.devices.processor_effect("kj.delay")->parameters) {
            auto* found = control<juce::Component>(delay_editor, juce::String(std::string(parameter.label)));
            require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                        delay_editor.getLocalBounds().contains(delay_editor.getLocalArea(found->getParentComponent(), found->getBounds())),
                    "A delay parameter has no control: " + std::string(parameter.id));
        }
        const auto before_delay = state.view.revision;
        auto* feedback = control<DeviceKnob>(delay_editor, "Feedback");
        require(feedback != nullptr, "The delay feedback knob is missing");
        transport.seek({});
        play(30);
        feedback->onDragStart();
        feedback->setValue(72, juce::sendNotificationSync);
        play(20);
        require(state.view.revision == before_delay, "A delay knob drag committed before its release");
        feedback->onDragEnd();
        ready();
        require(state.view.revision == before_delay + 1 &&
                    *device_value(state.devices.effective_effect(find_insert(track.value, delay_slot)->state), "feedback") ==
                        ParameterValue{72.0},
                "A delay knob drag did not make one revision");
        dispatch(undo);
        refresh_fx();
        ready();
        require(feedback->getValue() == 55, "Undo did not refresh the delay panel");
        transport.seek({});
        play(170);
        for (const bool darker : {false, true}) {
            theme.apply(darker);
            delay_editor.sendLookAndFeelChange();
            capture(darker ? "delay-dark" : "delay-light", 2, delay_editor);
        }
        theme.apply(dark);
        close_fx_editor();
        state.commit({RemoveInsert{track.value, delay_slot}, AddInsert{track.value, "kj.limiter", 0}});
        ready();

        // MIX-006 (#174): the equalizer panel. Its curve is a second way to the same parameters.
        state.commit({RemoveInsert{track.value, state.view.project->tracks.front().inserts.back().id}, AddInsert{track.value, "kj.eq", 0}, AddTrack{"Bass"}});
        const auto eq = find_insert(track.value, state.view.project->tracks.front().inserts.back().id)->id;
        ready();
        show_fx_editor(track.value, eq);
        require(fx_controls != nullptr, "The equalizer editor did not open");
        auto& third = *fx_controls;
        require(control<juce::Component>(third, "EQ panel") != nullptr, "The equalizer has no dedicated panel");
        const auto setting = [&](std::string_view parameter) {
            return std::visit([](auto item) { return static_cast<double>(item); },
                              *device_value(state.devices.effective_effect(find_insert(track.value, eq)->state), parameter));
        };
        const auto check_visible = [&](const juce::String& prefix) {
            for (const auto& parameter : state.devices.processor_effect("kj.eq")->parameters) {
                const auto name = juce::String(std::string(parameter.label));
                if (name.startsWith("Band ") != prefix.isNotEmpty() || !name.startsWith(prefix)) continue;
                auto* found = control<juce::Component>(third, name);
                require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                            third.getLocalBounds().contains(third.getLocalArea(found->getParentComponent(), found->getBounds())),
                        "An equalizer parameter has no control: " + std::string(parameter.id));
            }
        };
        check_visible({});
        for (int band = 1; band <= 16; ++band) {
            auto* tab = control<juce::Button>(third, "Band " + juce::String(band));
            require(tab != nullptr, "A band has no tab");
            tab->onClick();
            check_visible("Band " + juce::String(band) + " ");
        }
        auto* curve = control<juce::Component>(third, "Equalizer curve");
        require(curve != nullptr, "The equalizer has no curve");
        const auto mouse = [&](juce::Point<float> at, juce::Point<float> from, juce::ModifierKeys keys, bool moved) {
            const auto time = juce::Time::getCurrentTime();
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at, keys, 0, 0, 0, 0, 0, curve, curve, time, from, time, 1, moved);
        };
        const auto left_button = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
        // The screen spans 10 Hz to 30 kHz, and 12 dB in both directions.
        const auto spot = [&](double frequency, double gain) {
            const auto half = static_cast<float>(curve->getHeight() - 24) / 2;
            return juce::Point<float>(static_cast<float>(std::log(frequency / 10) / std::log(3'000.) * curve->getWidth()), half - static_cast<float>(gain / 12) * (half - 10));
        };
        const auto drag = [&](juce::Point<float> from, juce::Point<float> to, juce::ModifierKeys keys, const std::function<void()>& between = {}) {
            curve->mouseDown(mouse(from, from, keys, false));
            curve->mouseDrag(mouse(from + (to - from) / 2, from, keys, true));
            curve->mouseDrag(mouse(to, from, keys, true));
            if (between) between();
            curve->mouseUp(mouse(to, from, keys, true));
            ready();
        };
        transport.seek({});
        play(30);
        const auto flat = play(100);
        auto edits = state.view.revision;
        curve->mouseDoubleClick(mouse(spot(1'000, 6), spot(1'000, 6), left_button, false));
        ready();
        require(state.view.revision == edits + 1 && setting("b1-on") == 1 && setting("b1-shape") == 0 && std::abs(setting("b1-frequency") - 1'000) < 20 &&
                    std::abs(setting("b1-gain") - 6) < 0.1, "A double-click did not add one band");
        curve->mouseDoubleClick(mouse(spot(15, 3), spot(15, 3), left_button, false));
        curve->mouseDoubleClick(mouse(spot(14'000, -3), spot(14'000, -3), left_button, false));
        ready();
        require(setting("b2-shape") == 3 && setting("b3-shape") == 2, "The ends of the curve did not suggest a cut and a shelf");

        // A point moves two parameters. The movement is heard, its release is one revision and one undo step.
        edits = state.view.revision;
        drag(spot(1'000, 6), spot(200, 11), left_button, [&] {
            auto* knob = control<DeviceKnob>(third, "Band 1 Frequency");
            require(knob && std::abs(knob->getValue() - 200) < 8, "The knob does not follow the point");
            play(10);
            require(play(100) > flat * 1.3f && state.view.revision == edits, "A moving point was not heard before its release");
        });
        require(state.view.revision == edits + 1 && std::abs(setting("b1-frequency") - 200) < 8 && std::abs(setting("b1-gain") - 11) < 0.2, "A moved point did not commit once");
        dispatch(undo);
        refresh_fx();
        ready();
        require(std::abs(setting("b1-frequency") - 1'000) < 20 && std::abs(setting("b1-gain") - 6) < 0.1, "Undo did not take back the whole movement");
        const juce::ModifierKeys with_alt(juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
        drag(spot(1'000, 6), spot(1'000, -3), with_alt);
        require(std::abs(setting("b1-range") + 9) < 0.1 && std::abs(setting("b1-gain") - 6) < 0.1, "An Alt-drag did not set the range");
        // Several bands move together, in one step. Escape takes a movement back.
        const juce::ModifierKeys with_shift(juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::shiftModifier);
        const auto shelf = setting("b3-gain");
        curve->mouseDown(mouse(spot(14'000, -3), spot(14'000, -3), with_shift, false));
        curve->mouseUp(mouse(spot(14'000, -3), spot(14'000, -3), with_shift, false));
        edits = state.view.revision;
        drag(spot(1'000, 6), spot(1'000, 4), left_button);
        require(state.view.revision == edits + 1 && std::abs(setting("b1-gain") - 4) < 0.1 && std::abs(setting("b3-gain") - shelf + 2) < 0.1, "Two bands did not move together");
        drag(spot(1'000, 4), spot(3'000, 8), left_button, [&] { curve->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)); });
        require(state.view.revision == edits + 1 && std::abs(setting("b1-gain") - 4) < 0.1, "Escape did not take back a movement");
        juce::MouseWheelDetails turn{0, 0.5f, false, false, false};
        curve->mouseWheelMove(mouse(spot(1'000, 4), spot(1'000, 4), {}, false), turn);
        curve->mouseWheelMove(mouse(spot(1'000, 4), spot(1'000, 4), {}, false), turn);
        require(state.view.revision == edits + 1, "A turn of the wheel committed too early");
        for (int i = 0; i < 40 && state.view.revision == edits + 1; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(35));
            juce::Timer::callPendingTimersSynchronously();
        }
        ready();
        require(state.view.revision == edits + 2 && setting("b1-q") > 2, "The wheel did not change Q in one step");

        // Listening to one band changes no project. The key and the compared channel reach the screen.
        auto* alone = control<LampButton>(third, "Solo band");
        require(alone != nullptr, "The solo lamp is missing");
        alone->onClick();
        require(alone->getToggleState() && state.view.revision == edits + 2 && transport.listening(track.value, eq).size() == 1, "Solo is not a listening control");
        alone->onClick();
        require(transport.listening(track.value, eq).empty(), "Solo did not end");
        auto* compare = control<juce::ComboBox>(third, "Compare with a channel");
        require(compare && compare->getNumItems() == 2 && compare->getItemText(1) == "Bass", "The other channel is not offered");
        compare->setSelectedItemIndex(1, juce::sendNotificationSync);
        require(transport.effect_tap().channel.load() == state.view.project->tracks.back().id.value, "The other channel is not watched");

        // A picture of a real setting.
        state.commit({SetInsertParameter{track.value, eq, "b1-threshold", -50.0}, SetInsertParameter{track.value, eq, "b4-on", true},
                      SetInsertParameter{track.value, eq, "b4-frequency", 260.0}, SetInsertParameter{track.value, eq, "b4-gain", -5.0},
                      SetInsertParameter{track.value, eq, "b4-q", 2.0}, SetInsertParameter{track.value, eq, "b5-on", true},
                      SetInsertParameter{track.value, eq, "b5-frequency", 4'500.0}, SetInsertParameter{track.value, eq, "b5-gain", 5.0},
                      SetInsertParameter{track.value, eq, "b5-placement", std::int32_t{4}}});
        refresh_fx();
        ready();
        control<juce::Button>(third, "Band 1")->onClick();
        transport.seek({});
        for (int i = 0; i < 40; ++i) {
            play(4);
            std::this_thread::sleep_for(std::chrono::milliseconds(35));
            juce::Timer::callPendingTimersSynchronously();
        }
        for (const bool darker : {false, true}) {
            theme.apply(darker);
            third.sendLookAndFeelChange();
            capture(darker ? "eq-dark" : "eq-light", 2, third);
        }
        theme.apply(dark);
        edits = state.view.revision;
        control<juce::Button>(third, "Remove band")->onClick();
        ready();
        require(state.view.revision == edits + 1 && setting("b1-on") == 0 && setting("b1-gain") == 0, "Remove did not reset the band");
        close_fx_editor();
        require(transport.effect_tap().channel.load() == 0, "Closing the editor kept the other channel");

        // MIX-015 (#334): the modulation panel, its movement display and every control.
        state.commit({RemoveInsert{track.value, eq}, AddInsert{track.value, "kj.modulation", 0}});
        const auto modulation = state.view.project->tracks.front().inserts.back().id;
        state.commit({SetInsertParameter{track.value, modulation, "mode", std::int32_t{0}},
                      SetInsertParameter{track.value, modulation, "rate", .7},
                      SetInsertParameter{track.value, modulation, "depth", 4.0},
                      SetInsertParameter{track.value, modulation, "delay", 8.0},
                      SetInsertParameter{track.value, modulation, "feedback", 35.0},
                      SetInsertParameter{track.value, modulation, "mix", 65.0},
                      SetInsertParameter{track.value, modulation, "voices", std::int32_t{4}},
                      SetInsertParameter{track.value, modulation, "stereo-phase", 120.0},
                      SetInsertParameter{track.value, modulation, "low-cut", 120.0},
                      SetInsertParameter{track.value, modulation, "lfo-shape", std::int32_t{1}}});
        ready();
        show_fx_editor(track.value, modulation);
        require(fx_controls != nullptr, "The modulation editor did not open");
        auto& mod_editor = *fx_controls;
        require(control<juce::Component>(mod_editor, "Modulation panel") != nullptr, "The modulation has no dedicated panel");
        require(control<juce::Component>(mod_editor, "Movement display") != nullptr, "The modulation has no movement display");
        for (const auto& parameter : state.devices.processor_effect("kj.modulation")->parameters) {
            auto* found = control<juce::Component>(mod_editor, juce::String(std::string(parameter.label)));
            require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                        mod_editor.getLocalBounds().contains(mod_editor.getLocalArea(found->getParentComponent(), found->getBounds())),
                    "A modulation parameter has no control: " + std::string(parameter.id));
        }
        const auto before_mod = state.view.revision;
        auto* depth = control<DeviceKnob>(mod_editor, "Depth");
        require(depth != nullptr, "The modulation depth knob is missing");
        transport.seek({});
        play(20);
        depth->onDragStart();
        depth->setValue(7, juce::sendNotificationSync);
        play(16);
        require(state.view.revision == before_mod, "A modulation knob drag committed before its release");
        depth->onDragEnd();
        ready();
        require(state.view.revision == before_mod + 1 &&
                    *device_value(state.devices.effective_effect(find_insert(track.value, modulation)->state), "depth") ==
                        ParameterValue{7.0},
                "A modulation knob drag did not make one revision");
        dispatch(undo);
        refresh_fx();
        ready();
        require(depth->getValue() == 4, "Undo did not refresh the modulation panel");
        transport.seek({});
        for (int i = 0; i < 20; ++i) {
            play(4);
            juce::Timer::callPendingTimersSynchronously();
        }
        for (const bool darker : {false, true}) {
            theme.apply(darker);
            mod_editor.sendLookAndFeelChange();
            capture(darker ? "modulation-dark" : "modulation-light", 2, mod_editor);
        }
        theme.apply(dark);
        close_fx_editor();
        state.commit({RemoveInsert{track.value, modulation}, AddInsert{track.value, "kj.eq", 0}});
        ready();

        // MIX-008 (#192): the distortion panel, with a drive that follows the sound.
        state.commit({RemoveInsert{track.value, state.view.project->tracks.front().inserts.back().id}, AddInsert{track.value, "kj.distortion", 0}});
        const auto distortion = state.view.project->tracks.front().inserts.back().id;
        ready();
        show_fx_editor(track.value, distortion);
        require(fx_controls != nullptr, "The distortion editor did not open");
        auto& fourth = *fx_controls;
        require(control<juce::Component>(fourth, "Distortion panel") != nullptr, "The distortion has no dedicated panel");
        for (const auto& parameter : state.devices.processor_effect("kj.distortion")->parameters) {
            auto* found = control<juce::Component>(fourth, juce::String(std::string(parameter.label)));
            require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                        fourth.getLocalBounds().contains(fourth.getLocalArea(found->getParentComponent(), found->getBounds())),
                    "A distortion parameter has no control: " + std::string(parameter.id));
        }
        transport.seek({});
        play(20);
        const auto even = play(100);
        auto* louder = control<DeviceKnob>(fourth, "Output Level");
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
        auto* changed = control<LampButton>(fourth, "Listen to difference");
        auto* heard_key = control<LampButton>(fourth, "Listen to key");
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
            fourth.sendLookAndFeelChange();
            capture(darker ? "distortion-dark" : "distortion-light", 2, fourth);
        }
        theme.apply(dark);
        close_fx_editor();

        // MIX-007 (#175): the multiband panel. Edges and gains can be dragged on its display.
        state.commit({RemoveInsert{track.value, distortion}, AddInsert{track.value, "kj.multiband", 0}});
        const auto multiband = state.view.project->tracks.front().inserts.back().id;
        ready();
        show_fx_editor(track.value, multiband);
        require(fx_controls != nullptr, "The multiband editor did not open");
        auto& fifth = *fx_controls;
        require(control<juce::Component>(fifth, "Multiband Dynamics panel") != nullptr, "The multiband has no dedicated panel");
        const auto now = [&](std::string_view parameter) {
            return std::visit([](auto item) { return static_cast<double>(item); },
                              *device_value(state.devices.effective_effect(find_insert(track.value, multiband)->state), parameter));
        };
        for (int band = 0; band <= 6; ++band) {
            const auto prefix = band ? "Band " + juce::String(band) + " " : juce::String();
            if (band) control<juce::Button>(fifth, "Show band " + juce::String(band))->onClick();
            for (const auto& parameter : state.devices.processor_effect("kj.multiband")->parameters) {
                const auto name = juce::String(std::string(parameter.label));
                if (name.startsWith("Band ") != (band > 0) || !name.startsWith(prefix)) continue;
                auto* found = control<juce::Component>(fifth, name);
                require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                            fifth.getLocalBounds().contains(fifth.getLocalArea(found->getParentComponent(), found->getBounds())),
                        "A multiband parameter has no control: " + std::string(parameter.id));
            }
        }
        curve = control<juce::Component>(fifth, "Bands");
        require(curve != nullptr, "The multiband has no display");
        // The display spans 10 Hz to 30 kHz, and 15 dB in both directions.
        const auto point = [&](double frequency, double gain) {
            return juce::Point<float>(static_cast<float>(std::log(frequency / 10) / std::log(3'000.) * curve->getWidth()),
                                      static_cast<float>(curve->getHeight() * (0.5 - gain / 30)));
        };
        const auto click = [&](juce::Point<float> at) {
            curve->mouseDown(mouse(at, at, left_button, false));
            curve->mouseUp(mouse(at, at, left_button, false));
            ready();
        };
        transport.seek({});
        play(30);
        const auto plain = play(100);
        // A new insert has one band. The next one goes into the free space that is clicked.
        control<juce::Button>(fifth, "Show band 1")->onClick();
        control<juce::Button>(fifth, "Remove band")->onClick();
        ready();
        require(now("b1-on") == 0, "Remove did not switch off the first band");
        edits = state.view.revision;
        click(point(150, 5));
        require(state.view.revision == edits + 1 && now("b1-on") == 1 && std::abs(now("b1-low") - 75) < 3 && std::abs(now("b1-high") - 300) < 6,
                "A click did not add one band");
        control<juce::Button>(fifth, "Split band")->onClick();
        ready();
        require(state.view.revision == edits + 2 && now("b2-on") == 1 && now("b1-high") == now("b2-low"), "Split did not make two bands that meet");
        const auto shared = now("b1-high");
        // A shared edge moves both bands, a gain moves one. Each is heard while it moves and is one step.
        drag(point(shared, 5), point(120, 5), left_button, [&] {
            require(state.view.revision == edits + 2, "A moving edge committed before its release");
        });
        require(state.view.revision == edits + 3 && std::abs(now("b1-high") - 120) < 4 && now("b1-high") == now("b2-low"), "A shared edge did not move both bands once");
        control<juce::Button>(fifth, "Show band 1")->onClick();
        drag(point(95, 0), point(95, 10), left_button, [&] {
            auto* knob = control<DeviceKnob>(fifth, "Band 1 Output");
            require(knob && std::abs(knob->getValue() - 10) < 0.2, "The knob does not follow the band");
            play(10);
            const auto raised = play(100);
            require(raised > plain * 1.2f && state.view.revision == edits + 3, "A moving gain was not heard before its release: " + std::to_string(plain) + " and " + std::to_string(raised));
        });
        require(state.view.revision == edits + 4 && std::abs(now("b1-output") - 10) < 0.2, "A moved gain did not commit once");
        dispatch(undo);
        refresh_fx();
        ready();
        require(now("b1-output") == 0 && control<DeviceKnob>(fifth, "Band 1 Output")->getValue() == 0, "Undo did not refresh the multiband panel");
        edits = state.view.revision;
        drag(point(95, 0), point(95, -6), with_alt);
        require(state.view.revision == edits + 1 && std::abs(now("b1-above-range") + 18) < 0.2, "An Alt-drag did not set the range above");
        drag(point(95, 0), point(95, 5), left_button, [&] { curve->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)); });
        require(state.view.revision == edits + 1 && now("b1-output") == 0 && control<DeviceKnob>(fifth, "Band 1 Output")->getValue() == 0, "Escape did not take back a gain");
        auto* only = control<LampButton>(fifth, "Solo the band");
        require(only != nullptr, "The multiband solo lamp is missing");
        only->onClick();
        require(only->getToggleState() && transport.listening(track.value, multiband).size() == 1 && state.view.revision == edits + 1, "Solo is not a listening control");
        only->onClick();
        require(transport.listening(track.value, multiband).empty(), "Solo did not end");
        control<juce::Button>(fifth, "Raise all bands")->onClick();
        ready();
        require(state.view.revision == edits + 2, "Adjust all did not make one revision");
        control<juce::Button>(fifth, "Remove band")->onClick();
        ready();
        require(state.view.revision == edits + 3 && now("b1-on") == 0 && now("b2-on") == 1, "Remove did not switch one band off");

        // A picture of a real setting.
        std::vector<Command> setting_up;
        const auto put = [&](const char* id, ParameterValue value) { setting_up.push_back(SetInsertParameter{track.value, multiband, id, value}); };
        put("b2-on", false);
        state.commit(setting_up, state.view.revision);
        setting_up.clear();
        const std::array<std::array<double, 5>, 3> regions{{{40, 130, -34, -6, 1.5}, {130, 1'400, -36, -4, -1}, {1'400, 9'000, -44, -5, 2}}};
        for (std::size_t b = 0; b < regions.size(); ++b) {
            const auto prefix = "b" + std::to_string(b + 1) + "-";
            const auto add = [&](const char* field, ParameterValue value) { setting_up.push_back(SetInsertParameter{track.value, multiband, prefix + field, value}); };
            add("on", true);
            add("low", regions[b][0]);
            add("high", regions[b][1]);
            add("above-threshold", regions[b][2]);
            add("above-range", regions[b][3]);
            add("output", regions[b][4]);
        }
        put("b2-below-range", 5.0);
        state.commit(setting_up, state.view.revision);
        refresh_fx();
        ready();
        control<juce::Button>(fifth, "Show band 2")->onClick();
        transport.seek({});
        for (int i = 0; i < 40; ++i) {
            play(4);
            std::this_thread::sleep_for(std::chrono::milliseconds(35));
            juce::Timer::callPendingTimersSynchronously();
        }
        for (const bool darker : {false, true}) {
            theme.apply(darker);
            fifth.sendLookAndFeelChange();
            capture(darker ? "multiband-dark" : "multiband-light", 2, fifth);
        }
        theme.apply(dark);
        close_fx_editor();

        // MIX-009 (#209): the envelope panel. Its stages and its drawn line are dragged on the display, and a muted track plays it.
        state.commit({RemoveInsert{track.value, multiband}, AddTrack{"Trigger"}, AddInsert{track.value, "kj.envelope", 0}});
        const auto envelope = state.view.project->tracks.front().inserts.back().id;
        const auto player = state.view.project->tracks.back().id;
        state.commit({SetTrackMute{player, true}, AddClip{player, "Hits", {}, {9'600}}});
        std::vector<Command> hits;
        for (int beat = 0; beat < 10; ++beat)
            hits.push_back(AddNote{state.view.project->tracks.back().clips.front().id, {{beat * 960 + 240}, {240}, 60, 100}});
        state.commit(hits, state.view.revision);
        ready();
        show_fx_editor(track.value, envelope);
        require(fx_controls != nullptr, "The envelope editor did not open");
        auto& sixth = *fx_controls;
        const auto chosen = [&](std::string_view parameter) {
            return std::visit([](auto item) { return static_cast<double>(item); },
                              *device_value(state.devices.effective_effect(find_insert(track.value, envelope)->state), parameter));
        };
        const auto select = [&](const char* name, int id) {
            auto* box = control<juce::ComboBox>(sixth, name);
            require(box && box->isVisible(), std::string("A menu of the envelope is missing: ") + name);
            box->setSelectedId(id, juce::sendNotificationSync);
            ready();
        };
        // Every parameter has a control for the trigger and shape where it acts.
        std::set<std::string_view> reached;
        for (const int drawn : {1, 2}) {
            select("Shape", drawn);
            for (int start = 1; start <= 4; ++start) {
                select("Trigger", start);
                for (const auto& parameter : state.devices.processor_effect("kj.envelope")->parameters) {
                    auto* found = control<juce::Component>(sixth, juce::String(std::string(parameter.label)));
                    require(found != nullptr, "An envelope parameter has no control: " + std::string(parameter.id));
                    if (!found->isVisible()) continue;
                    require(found->getWidth() >= 24 && found->getHeight() >= 20 &&
                                sixth.getLocalBounds().contains(sixth.getLocalArea(found->getParentComponent(), found->getBounds())),
                            "An envelope control does not fit: " + std::string(parameter.id));
                    reached.insert(parameter.id);
                }
                auto* key_source = control<juce::ComboBox>(sixth, "Sidechain source");
                auto* note_source = control<juce::ComboBox>(sixth, "Notes source");
                require(key_source && note_source &&
                            key_source->getParentComponent()->isVisible() == (start == 2 || start == 3) &&
                            note_source->getParentComponent()->isVisible() == (start == 1), "The envelope shows the wrong source");
            }
        }
        require(reached.size() == state.devices.processor_effect("kj.envelope")->parameters.size(), "An envelope parameter is never shown");

        select("Trigger", 1);
        select("Shape", 1);
        edits = state.view.revision;
        select("Notes source", control<juce::ComboBox>(sixth, "Notes source")->getNumItems()); // The last track.
        require(state.view.revision == edits + 1 && find_insert(track.value, envelope)->notes == player, "The notes source was not committed");
        transport.seek({});
        const auto before_hit = play(12); // The first note starts after 125 ms.
        const auto after_hit = play(20);
        require(before_hit < 0.001f && after_hit > 0.01f, "The notes of a muted track did not open the envelope");

        curve = control<juce::Component>(sixth, "Envelope display");
        require(curve != nullptr, "The envelope has no display");
        // The places of the corners follow the rooms of the stages.
        const auto place = [&](double x, double y) {
            return juce::Point<float>(9 + static_cast<float>(x) * static_cast<float>(curve->getWidth() - 18), static_cast<float>(curve->getHeight() - 9) - static_cast<float>(y) * static_cast<float>(curve->getHeight() - 18));
        };
        const auto peak_at = 0.27 * std::pow(chosen("attack") / 5'000, 0.3), corner = peak_at + 0.27 * std::pow(chosen("decay") / 10'000, 0.3);
        edits = state.view.revision;
        drag(place(corner, chosen("sustain") / 100), place(peak_at + 0.135, 0.8), left_button, [&] {
            require(state.view.revision == edits, "A moving corner committed before its release");
            require(std::abs(control<DeviceKnob>(sixth, "Sustain")->getValue() - 80) < 1, "The knobs do not follow the corner");
        });
        require(state.view.revision == edits + 1 && std::abs(chosen("decay") - 10'000 * std::pow(0.5, 1 / 0.3)) < 60 && std::abs(chosen("sustain") - 80) < 1,
                "A dragged corner did not set decay and sustain once");
        dispatch(undo);
        refresh_fx();
        ready();
        require(chosen("sustain") == 50 && control<DeviceKnob>(sixth, "Sustain")->getValue() == 50, "Undo did not refresh the envelope panel");

        select("Shape", 2);
        edits = state.view.revision;
        select("Load shape", 5);
        curve->mouseDoubleClick(mouse(place(0.5, 0.9), place(0.5, 0.9), left_button, false));
        ready();
        drag(place(0.5, 0.9), place(0.25, 0.2), left_button);
        const auto* envelope_device = state.devices.processor_effect("kj.envelope");
        const auto line = [&](const char* field) {
            const std::vector<DeviceParameter> first{{"first", std::int32_t{0}}};
            const auto rows = run_query(*envelope_device, provider_operation(*envelope_device, "shape-points"), {find_insert(track.value, envelope)->state, {}, first});
            return std::visit([](auto item) { return static_cast<double>(item); }, std::ranges::find(rows, field, &DeviceParameter::id)->value);
        };
        require(state.view.revision == edits + 3 && line("points") == 3 && std::abs(line("time1") - 25) < 0.5 && std::abs(line("value1") - 20) < 0.5,
                "Drawing a point did not make one step for each action");
        curve->mouseDoubleClick(mouse(place(0.25, 0.2), place(0.25, 0.2), left_button, false));
        ready();
        require(line("points") == 2, "A double-click did not remove the point");
        select("Load shape", 1);

        const auto picture = [&](const juce::String& name) {
            refresh_fx();
            ready();
            transport.seek({});
            play(500);
            for (const bool darker : {false, true}) {
                theme.apply(darker);
                fx_controls->sendLookAndFeelChange();
                capture(name + (darker ? "-dark" : "-light"), 2, *fx_controls);
            }
        };
        picture("envelope-drawn");
        state.commit({SetInsertParameter{track.value, envelope, "shape", std::int32_t{0}}, SetInsertParameter{track.value, envelope, "attack", 60.0},
                      SetInsertParameter{track.value, envelope, "hold", 40.0}, SetInsertParameter{track.value, envelope, "filter", std::int32_t{2}}});
        picture("envelope-notes");
        state.commit({SetInsertParameter{track.value, envelope, "trigger", std::int32_t{2}}, SetInsertParameter{track.value, envelope, "attack", 1.0}});
        picture("envelope-hits");
        theme.apply(dark);
        close_fx_editor();

        // MIX-011 (#237): the IR Loader. A file gives it a sound, and every choice of audio is one undo step.
        std::vector<float> cabinet(9'600), room(96'000);
        for (std::size_t i = 0; i < cabinet.size(); ++i) {
            const auto t = static_cast<double>(i) / 48'000;
            cabinet[i] = static_cast<float>(std::exp(-90 * t) * std::sin(2 * std::numbers::pi * 110 * t) + std::exp(-700 * t) * std::sin(2 * std::numbers::pi * 2'400 * t));
        }
        std::uint32_t seed = 1;
        for (std::size_t i = 0; i < room.size(); ++i) {
            seed = seed * 1'664'525 + 1'013'904'223;
            room[i] = static_cast<float>(std::exp(-5e-5 * static_cast<double>(i)) * (static_cast<double>(seed >> 8) / 8'388'608 - 1));
        }
        state.commit({AdmitAudioAsset{"Cab 4x12", AssetMedia::create(48'000, 1, cabinet)}, AdmitAudioAsset{"Stone Room", AssetMedia::create(48'000, 1, room)},
                      AddInsert{track.value, "kj.convolver", 0}});
        const auto loader = state.view.project->tracks.front().inserts.back().id;
        ready();
        show_fx_editor(track.value, loader);
        require(fx_controls != nullptr, "The IR Loader did not open");
        auto& seventh = *fx_controls;
        require(control<juce::Component>(seventh, "IR Loader panel") != nullptr, "The IR Loader has no dedicated panel");
        for (const auto& parameter : state.devices.processor_effect("kj.convolver")->parameters) {
            auto* found = control<juce::Component>(seventh, juce::String(std::string(parameter.label)));
            require(found && found->isVisible() && found->getWidth() >= 24 && found->getHeight() >= 20 &&
                        seventh.getLocalBounds().contains(seventh.getLocalArea(found->getParentComponent(), found->getBounds())),
                    "An IR Loader parameter has no control: " + std::string(parameter.id));
        }
        const auto bound = [&](const char* binding) { return bound_audio_asset(find_insert(track.value, loader)->state, binding); };
        const auto& loaded = state.view.project->assets;
        const auto cab = loaded[loaded.size() - 2].id, stone = loaded.back().id;
        const auto press = [&](const char* name) {
            auto* button = control<juce::Button>(seventh, name);
            require(button && button->isEnabled(), std::string("An arrow is missing: ") + name);
            button->onClick();
            ready();
        };
        edits = state.view.revision;
        press("Previous IR A"); // From an empty slot it enters the list at its end.
        press("Previous IR A");
        press("Previous IR B");
        require(state.view.revision == edits + 3 && bound("ir-a") == cab && bound("ir-b") == stone, "The arrows did not choose the audio");
        auto* zone = dynamic_cast<juce::FileDragAndDropTarget*>(control<juce::Component>(seventh, "IR B waveform"));
        require(zone && zone->isInterestedInFileDrag({"/room.wav"}) && !zone->isInterestedInFileDrag({"/room.txt"}), "A slot takes the wrong files");
        transport.seek({});
        play(20);
        require(play(60) > 0.001f, "The IR Loader is silent");
        auto* across = control<DeviceKnob>(seventh, "Blend");
        edits = state.view.revision;
        across->onDragStart();
        across->setValue(35, juce::sendNotificationSync);
        play(10);
        require(state.view.revision == edits, "Blend committed before its release");
        across->onDragEnd();
        ready();
        require(state.view.revision == edits + 1, "A Blend drag did not make one revision");
        state.commit({SetInsertParameter{track.value, loader, "length", 900.0}, SetInsertParameter{track.value, loader, "invert-b", true}});
        close_fx_editor();
        ready();
        show_fx_editor(track.value, loader);
        picture("ir-loader");
        theme.apply(dark);
        close_fx_editor();

        // ADR-103: a device that is slow on purpose stands out in the FX chain and in the mixer.
        auto slow = std::make_shared<InstrumentProvider>();
        slow->id = "test.slow";
        slow->name = "Slow Effect";
        slow->schema = 1;
        slow->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<SlowEffect>(); };
        const_cast<DeviceCatalog&>(state.devices).admit_effect(std::move(slow));
        state.commit({AddInsert{track.value, "kj.eq", 0}, AddInsert{track.value, "test.slow", 0}});
        ready();
        transport.seek({});
        play(120);
        const auto& chain = state.view.project->tracks.front().inserts;
        const auto heavy = transport.load(track.value, chain.back().id);
        require(heavy && heavy->average >= 0.55f && heavy->worst >= heavy->average, "The slow effect does not show its load");
        for (const auto& item : chain) {
            const auto load = transport.load(track.value, item.id);
            require(load && (item.id == chain.back().id || load->average < heavy->average / 2), "A neighbor of the slow effect has no load or a wrong one");
        }
        const auto played = transport.load(track.value, {});
        require(played && played->average < heavy->average / 2, "The instrument has no load or a wrong one");
        fx_chain.setSize(500, 440);
        fx_chain.show(track.value);
        const std::function<int(juce::Component&)> readouts = [&](juce::Component& parent) {
            int found = 0;
            for (auto* child : parent.getChildren()) {
                if (auto* readout = dynamic_cast<LoadReadout*>(child); readout && readout->isVisible() && readout->getWidth() > 60) ++found;
                found += readouts(*child);
            }
            return found;
        };
        require(readouts(fx_chain) == static_cast<int>(chain.size()), "An effect of the chain does not show its load");
        mixer.setSize(700, 560);
        mixer.refresh();
        mixer.tick(transport);
        const std::function<bool(juce::Component&)> shown = [&](juce::Component& parent) {
            return std::ranges::any_of(parent.getChildren(), [&](juce::Component* child) {
                auto* button = dynamic_cast<juce::TextButton*>(child);
                return (button && button->getButtonText().startsWith("FX ") && button->getTooltip().contains("CPU")) || shown(*child);
            });
        };
        require(shown(mixer), "The mixer does not show the load of the effects");
        for (const bool darker : {false, true}) {
            theme.apply(darker);
            fx_chain.sendLookAndFeelChange();
            mixer.sendLookAndFeelChange();
            capture(darker ? "load-chain-dark" : "load-chain-light", 2, fx_chain);
            capture(darker ? "load-mixer-dark" : "load-mixer-light", 2, mixer);
        }
        theme.apply(dark);
        // A bypassed effect does not run, so it shows none.
        state.commit({BypassInsert{track.value, chain.back().id, true}});
        ready();
        fx_chain.refresh();
        require(readouts(fx_chain) == static_cast<int>(state.view.project->tracks.front().inserts.size()) - 1, "A bypassed effect shows a load");
        transport.stop();
        std::cout << "PASS live effect panel\n";
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL live effect panel: " << error.what() << '\n';
        return false;
    }
}
} // namespace kj::ui
