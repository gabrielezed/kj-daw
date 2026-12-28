// ADR-065: knobs of an instrument that is edited in place are heard while they move. ADR-068: its dedicated panel
// reaches the public parameters and operations.
#include "patterns/KitPicker.hpp"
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
        const auto capture = [&](const juce::String& name, float scale) {
            const auto image = instrument_editor.createComponentSnapshot(instrument_editor.getLocalBounds(), true, scale);
            const auto file = folder.getChildFile(name + ".png");
            file.deleteFile();
            juce::FileOutputStream stream(file);
            require(stream.openedOk() && juce::PNGImageFormat().writeImageToStream(image, stream), "Cannot capture the instrument");
        };
        instrument_editor.max_height = 1'200;
        instrument_editor.max_width = 1'100;
        instrument_editor.fit();
        for (const auto scale : {1.0f, 1.5f, 2.0f}) capture("panel-" + juce::String(juce::roundToInt(scale * 100)), scale);
        state.commit({SetDeviceParameter{track, "tune", 5.0}});
        instrument_editor.refresh(); // The verification window is not on screen, so changes do not refresh it.
        require(patches->getSelectedId() == 0, "An edited patch still showed its name");
        dispatch(undo);
        instrument_editor.refresh();
        require(patches->getSelectedId() == 10, "Undo did not show the patch name again");
        dispatch(undo);
        instrument_editor.refresh();
        require(state.view.project->tracks.front().instrument == plain && patches->getSelectedId() == 0, "Undo did not restore the sound");
        {
            // #244: the label of the instrument, and its lamp once the sound changed.
            auto* tag = control<TagButton>(instrument_editor, "Add label");
            require(tag && !tag->getBounds().isEmpty(), "The instrument has no label field");
            state.commit({SetDeviceLabel{track, "Verse pad"}});
            instrument_editor.refresh();
            require(tag->shown().shown == "Verse pad" && !tag->shown().outdated, "The instrument does not show its label");
            state.commit({SetDeviceParameter{track, "tune", 5.0}});
            instrument_editor.refresh();
            require(tag->shown().outdated && tag->getTooltip().contains("may be out of date"), "The instrument does not mark an old label");
            capture("label", 1.0f);
            dispatch(undo);
            dispatch(undo);
            instrument_editor.refresh();
            require(tag->shown().shown.isEmpty(), "Undo did not remove the label");
        }

        // One control of each section reaches the public state, in one revision each.
        const auto stored = [&](std::string_view parameter) {
            return *device_value(state.devices.effective(state.view.project->tracks.front().instrument), parameter);
        };
        const auto turn = [&](const char* title, const char* parameter, double to) {
            auto* knob = control<DeviceKnob>(instrument_editor, title);
            require(knob && knob->getWantsKeyboardFocus() && !knob->getBounds().isEmpty(), title);
            const auto base = state.view.revision;
            knob->onDragStart();
            knob->setValue(to, juce::sendNotificationSync);
            knob->onDragEnd();
            const auto now = std::visit([](auto item) { return static_cast<double>(item); }, stored(parameter));
            require(state.view.revision == base + 1 && std::abs(now - to) < 1e-6, title);
        };
        const auto choose = [&](const char* title, const char* parameter, int item, std::int32_t to) {
            auto* menu = control<juce::ComboBox>(instrument_editor, title);
            require(menu != nullptr, title);
            menu->setSelectedId(item, juce::sendNotificationSync);
            require(stored(parameter) == ParameterValue(to), title);
        };
        turn("Osc 2 Detune", "osc2-detune", 30);
        turn("PM 2 to 1", "pm-2-1", 25);
        turn("Noise Level", "noise-level", 20);
        turn("Filter Resonance", "filter-resonance", 40);
        turn("Amp Decay", "amp-decay", 900);
        turn("Env 2 Sustain", "env2-sustain", 35);
        turn("LFO 1 Rate", "lfo1-rate", 4);
        choose("Mod 1 Source", "mod1-source", 4, 3);
        turn("Mod 1 Amount", "mod1-amount", -30);
        turn("Glide", "glide", 120);
        auto* osc = control<juce::Button>(instrument_editor, "Osc 2 On");
        require(osc && osc->onClick, "Osc 2 On");
        osc->setToggleState(true, juce::dontSendNotification);
        osc->onClick();
        require(stored("osc2-on") == ParameterValue(true), "Osc 2 On");

        // Every parameter has a control with an accessible name.
        for (const auto& parameter : state.devices.find(type)->parameters)
            require(control<juce::Component>(instrument_editor, juce::String(std::string(parameter.label))) != nullptr, "A parameter has no control");

        // One stroke in the drawing area is one revision, and the public query reads the same points.
        choose("Osc 1 Wave", "osc1-wave", 5, 4);
        auto* draw = control<juce::Button>(instrument_editor, "Draw waves of oscillator 1");
        auto* canvas = control<juce::Component>(instrument_editor, "Wave drawing");
        require(draw && draw->isVisible() && canvas, "The user wave cannot be drawn");
        draw->onClick();
        require(canvas->getParentComponent()->isVisible() && canvas->getWidth() > 256, "The drawing area did not open");
        const auto stroke = [&](std::initializer_list<juce::Point<float>> path) {
            const auto now = juce::Time::getCurrentTime();
            const auto event = [&](juce::Point<float> at, bool dragged) {
                return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier,
                    0, 0, 0, 0, 0, canvas, canvas, now, *path.begin(), now, 1, dragged);
            };
            canvas->mouseDown(event(*path.begin(), false));
            for (const auto at : path) canvas->mouseDrag(event(at, true));
            canvas->mouseUp(event(*(path.end() - 1), true));
        };
        const auto read = [&](const char* operation, const char* arguments) {
            const auto& provider = *state.devices.find(type);
            const auto& query = provider_operation(provider, operation);
            const auto decoded = decode_operation_arguments(query, arguments);
            const auto device = state.devices.effective(state.view.project->tracks.front().instrument);
            return query.query({device, {}, decoded});
        };
        const auto wide = static_cast<float>(canvas->getWidth()), high = static_cast<float>(canvas->getHeight());
        const auto drawn = state.view.revision;
        stroke({{2, high - 3}, {wide * 0.5f, 3}, {wide - 2, high - 3}});
        const auto points = read("wave-points", "wave=i:0,first=i:128");
        require(state.view.revision == drawn + 1 && std::get<std::int32_t>(points[0].value) == 0 && std::get<std::int32_t>(points[2].value) > 950,
                "A stroke did not draw the wave in one revision");
        capture("panel-draw", 1.0f);
        dispatch(undo);
        instrument_editor.refresh();
        require(read("wave-points", "wave=i:0,first=i:128") != points, "Undo kept the stroke");
        control<juce::Button>(instrument_editor, "HARMONICS")->onClick();
        stroke({{2, 3}, {wide * 0.04f, high * 0.5f}});
        const auto levels = read("wave-harmonics", "wave=i:0,first=i:0,part=i:0");
        require(std::get<double>(levels[2].value) > 0.95 && std::get<double>(levels[4].value) > 0.1, "A stroke did not set the harmonics");
        capture("panel-harmonics", 1.0f);
        control<juce::Button>(instrument_editor, "Close")->onClick();
        require(!canvas->getParentComponent()->isVisible(), "The drawing area did not close");
        for (int i = 0; i < 40 && state.view.project->tracks.front().instrument != plain; ++i) dispatch(undo);
        require(state.view.project->tracks.front().instrument == plain, "Undo did not restore the panel edits");
        instrument_editor.refresh();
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

        // INST-004: sounds in groups become tracks, and the drum panel holds every control and its sample.
        const auto& drum = *state.devices.find("kj.drum");
        const auto* sounds = sound_operation(drum);
        require(sounds && !sound_operation(*state.devices.find(type)), "Only sorted sounds are offered as tracks");
        const auto& choices = sounds->arguments.front().choices;
        const auto pattern = PatternId{state.commit({AddPattern{"Beat", {3'840}}}).front()};
        state.selection.pattern = pattern;
        const auto empty = state.view.project;
        const auto start = state.view.revision;
        rack.add_sounds({&drum, sounds, choices[0], true}, std::span(choices).first(3), "Kit");
        const auto& made = *state.view.project;
        require(state.view.revision == start + 1 && made.tracks.size() == empty->tracks.size() + 3 && made.groups.size() == empty->groups.size() + 1 &&
                find_pattern(made, pattern)->lanes.size() == 3, "A kit was not added in one revision");
        for (std::size_t i = 0; i < 3; ++i) {
            const auto& added = made.tracks[empty->tracks.size() + i];
            require(added.name == choices[i].label && added.instrument.type == drum.id && added.output == made.groups.back().id,
                    "A sound of the kit has another name, instrument or group");
        }
        dispatch(undo);
        require(state.view.project->tracks == empty->tracks && state.view.project->groups == empty->groups && state.view.project->patterns == empty->patterns,
                "Undo did not remove the kit");
        rack.add_sounds({&drum, sounds, choices[0], false}, std::span(choices).first(1));
        const auto hit = state.view.project->tracks.back().id;
        const auto chosen = [&] { return state.devices.effective(state.view.project->tracks.back().instrument); };

        show_instrument(hit);
        instrument_editor.max_height = 1'200;
        instrument_editor.max_width = 1'100;
        instrument_editor.fit();
        for (const auto& parameter : drum.parameters)
            require(control<juce::Component>(instrument_editor, juce::String(std::string(parameter.label))) != nullptr, "A drum parameter has no control");
        auto* menu = control<juce::ComboBox>(instrument_editor, "Load Sound");
        require(menu && menu->getNumItems() == static_cast<int>(choices.size()) && menu->getSelectedId() == 1, "The drum does not show its sound");
        capture("drum-panel", 1.5f);
        auto* tune = control<juce::TextButton>(instrument_editor, "Tune to Key");
        require(tune && tune->isEnabled(), "A kick cannot be tuned to a key");
        state.commit({InvokeDeviceOperation{hit, "load-sound", "sound=i:5"}}); // A hat has no tone.
        instrument_editor.refresh();
        require(!tune->isEnabled(), "A hat can be tuned to a key");
        menu->setSelectedId(25, juce::sendNotificationSync);
        require(menu->getText() == juce::String(std::string(choices[24].label)) && *device_value(chosen(), "drive") == ParameterValue(14.0),
                "The menu loaded another sound");
        std::vector<float> wave;
        for (int i = 0; i < 24'000; ++i) wave.push_back(static_cast<float>(std::sin(i * 0.05) * std::exp(-i / 6'000.0)));
        state.commit({AdmitAudioAsset{"Hit", AssetMedia::create(48'000, 1, wave)}});
        instrument_editor.refresh();
        auto* sample = control<juce::ComboBox>(instrument_editor, "Sample");
        require(sample && sample->getNumItems() >= 2 && !sample->getBounds().isEmpty(), "The drum has no sample picker");
        sample->setSelectedId(sample->getNumItems(), juce::sendNotificationSync);
        require(bound_audio_asset(chosen(), "sample").value != 0, "The drum did not take the sample");
        state.commit({SetDeviceParameter{hit, "sample-level", 80.0}});
        instrument_editor.refresh();
        capture("drum-panel-sample", 1.5f);
        auto* pad = control<juce::Button>(instrument_editor, "Hit");
        require(pad && pad->onClick, "The drum has no pad");
        transport.verify_device(48'000, block);
        pad->onClick();
        require(transport.error().isEmpty(), "The pad did not play a drum with a sample");
        close_properties();

        KitPicker picker(theme, sounds->arguments.front(), choices[0].group);
        std::size_t accepted = 0;
        picker.accept = [&](const auto& taken) { accepted = taken.size(); };
        auto* add = dynamic_cast<juce::Button*>(picker.getChildComponent(picker.getNumChildComponents() - 1));
        require(add && add->onClick, "The kit cannot be added");
        add->onClick();
        require(accepted == 8, "The kit does not start with every sound");
        const auto image = picker.createComponentSnapshot(picker.getLocalBounds(), true, 2.0f);
        juce::FileOutputStream picture(folder.getChildFile("drum-kit.png"));
        require(picture.openedOk() && juce::PNGImageFormat().writeImageToStream(image, picture), "Cannot capture the kit");
        std::cout << "PASS live instrument knobs\n";
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL live instrument knobs: " << error.what() << '\n';
        return false;
    }
}
} // namespace kj::ui
