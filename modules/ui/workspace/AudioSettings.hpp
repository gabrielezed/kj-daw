#pragma once

#include "SettingsPanel.hpp"
#include "../transport/Transport.hpp"

namespace kj::ui {

// The audio system, device and format of this computer. Choices wait for Apply, because opening a device stops the
// sound. A device that does not open leaves the previous one in use.
class AudioSettings final : public SettingsSection, private juce::ChangeListener {
public:
    AudioSettings(Theme& appearance, Transport& playback, std::function<void()> on_change, std::function<void()> on_timing,
                  std::function<bool()> multicore_getter, std::function<void(bool)> multicore_setter)
        : SettingsSection(appearance, "Audio"), transport(playback), changed(std::move(on_change)), timing_changed(std::move(on_timing)),
          multicore_enabled(std::move(multicore_getter)), multicore_changed(std::move(multicore_setter)),
          multicore(std::make_unique<SettingsSwitch>(appearance, "Play the mix on several cores",
              "Live playback runs independent tracks on several CPU cores. Off by default.")) {
        const auto add = [this](juce::ComboBox& box, const char* name, const char* words) {
            box.setTitle(name);
            back.addAndMakeVisible(box);
            entries.push_back({name, words, {&box}});
        };
        add(backend, "Audio system", "wasapi directsound asio alsa jack driver");
        add(device, "Output device", "speakers headphones interface sound card");
        add(channels, "Output channels", "stereo mono pair");
        add(input, "Input device", "record recording microphone guitar line in");
        add(rate, "Sample rate", "khz hz frequency");
        add(buffer, "Buffer size", "latency delay samples");
        backend.onChange = [this] { stage_system(); };
        device.onChange = [this] { stage_device(); };
        for (auto* box : {&channels, &input, &rate, &buffer}) box->onChange = [this] { stage(); };
        listen.setTitle("Input for the measurement");
        back.addAndMakeVisible(listen);
        measure.setTooltip("Connect output 1 to this input with a cable. KJ plays three short bursts of noise, so turn the speakers down first");
        measure.onClick = [this] {
            transport.probe_message.clear();
            if (!transport.measure_round_trip(static_cast<unsigned>(std::max(1, listen.getSelectedId()))))
                say(transport.recording() ? "Stop the recording first" : "The input did not open: " + transport.error(), true);
        };
        back.addAndMakeVisible(measure);
        forget.setTooltip("Uses the delay that the driver reports");
        forget.onClick = [this] {
            transport.measured_round_trip.reset();
            transport.probe_message.clear();
            if (timing_changed) timing_changed();
        };
        back.addAndMakeVisible(forget);
        offset.setTitle("Recording offset in frames");
        offset.setTooltip("Moves new recordings earlier, or later when it is negative. Double-click for zero");
        offset.setRange(-max_recording_offset, max_recording_offset, 1);
        offset.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 70, 18);
        offset.setDoubleClickReturnValue(true, 0);
        offset.setWantsKeyboardFocus(true);
        offset.onValueChange = [this] {
            transport.recording_offset = std::llround(offset.getValue());
            if (timing_changed) timing_changed();
        };
        back.addAndMakeVisible(offset);
        entries.push_back({"Recording offset", "latency compensation round trip measure cable alignment", {&offset, &measure}});
        back.addAndMakeVisible(*multicore);
        multicore->lamp.onClick = [this] {
            if (multicore_changed) multicore_changed(multicore->lamp.getToggleState());
            sync();
        };
        entries.push_back({multicore->getName(), "multicore multi-core parallel cores cpu threads performance live playback", {&multicore->lamp}});
        // ASIO drivers such as ASIO4ALL configure buffers and routing in their own panel.
        back.addChildComponent(driver);
        driver.setTitle("Open the driver's control panel");
        driver.onClick = [this] {
            auto* active = transport.manager.getCurrentAudioDevice();
            if (!active || !active->hasControlPanel()) return;
            transport.stop();
            if (active->showControlPanel()) transport.manager.restartLastAudioDevice();
            load();
            if (changed) changed();
        };
        apply_button.setTooltip("Opens the chosen device. Playback stops");
        apply_button.onClick = [this] { apply(); };
        revert.setTooltip("Forgets the choices that are not applied");
        revert.onClick = [this] { load(); };
        addAndMakeVisible(apply_button);
        addAndMakeVisible(revert);
        preferred_height = 158 + gap + 78 + gap + 64 + gap + input_height + gap + 48 + gap + 30;
        apply_theme();
        sync();
        transport.manager.addChangeListener(this);
    }
    ~AudioSettings() override { transport.manager.removeChangeListener(this); }

    // The device opens on demand, so an idle session starts it here.
    void shown() override {
        transport.open();
        for (auto* type : transport.manager.getAvailableDeviceTypes()) type->scanForDevices();
        if (!staged) load();
        if (!staged && !transport.manager.getCurrentAudioDevice()) say(transport.error(), true);
    }
    // The default is the default device of the first audio system. It also waits for Apply.
    void restore() override {
        load();
        auto* type = default_type();
        if (!type) return;
        fill_systems(type->getTypeName());
        fill_devices(*type);
        fill_inputs(*type, {});
        forget_format();
        if (multicore_changed) multicore_changed(false);
        sync();
        defaults = true;
        stage(true);
    }
    void apply_theme() override {
        apply_button.setColour(juce::TextButton::buttonColourId, theme.colors.accent);
        apply_button.setColour(juce::TextButton::textColourOffId, theme.colors.well);
        repaint();
    }
    void sync() override {
        if (multicore_enabled) multicore->lamp.setToggleState(multicore_enabled(), juce::dontSendNotification);
        std::array<float, meters> now{};
        for (std::size_t i = 0; i < now.size(); ++i) now[i] = transport.input_level(static_cast<unsigned>(i + 1));
        const auto facts = std::tuple(transport.round_trip(), transport.reported_round_trip(), transport.measured_round_trip,
                                      transport.input_count(), transport.measuring(), transport.probe_message);
        if (now != levels) { levels = now; repaint(meter); }
        if (facts != shown_facts) {
            shown_facts = facts;
            const auto chosen = std::max(1, listen.getSelectedId());
            const auto count = static_cast<int>(transport.input_count());
            listen.clear(juce::dontSendNotification);
            for (int i = 1; i <= count; ++i) listen.addItem("Input " + juce::String(i), i);
            listen.setTextWhenNoChoicesAvailable("No input");
            listen.setSelectedId(count ? std::min(chosen, count) : 0, juce::dontSendNotification);
            listen.setEnabled(count > 0);
            measure.setEnabled(count > 0 && !transport.measuring());
            measure.setButtonText(transport.measuring() ? "Measuring..." : "Measure with a Cable");
            forget.setEnabled(transport.measured_round_trip.has_value());
            repaint();
        }
        if (static_cast<double>(transport.recording_offset) != offset.getValue() && !offset.isMouseButtonDown())
            offset.setValue(static_cast<double>(transport.recording_offset), juce::dontSendNotification);
    }
    bool waiting() const { return staged; }
    juce::String summary() const { return message.isEmpty() ? transport.device_text() : message; }

    void resized() override {
        back.setBounds(getLocalBounds());
        back.panels.clear();
        auto area = getLocalBounds();
        labels.clear();
        const auto line = [this](juce::Rectangle<int> bounds, juce::ComboBox& box) {
            labels.push_back({box.getTitle(), bounds.removeFromLeft(120)});
            box.setBounds(bounds);
        };
        auto output = panel(area.removeFromTop(158), "Output");
        for (auto* box : {&backend, &device, &channels}) {
            line(output.removeFromTop(28), *box);
            output.removeFromTop(10);
        }
        area.removeFromTop(gap);
        auto format = panel(area.removeFromTop(78), "Format").removeFromTop(28);
        const auto width = (format.getWidth() - 24) / 2;
        line(format.removeFromLeft(width), rate);
        format.removeFromLeft(24);
        line(format, buffer);
        area.removeFromTop(gap);
        auto playback = panel(area.removeFromTop(64), "Live Playback");
        multicore->setBounds(playback.removeFromTop(38));
        area.removeFromTop(gap);
        auto recording = panel(area.removeFromTop(input_height), "Input");
        line(recording.removeFromTop(28), input);
        recording.removeFromTop(10);
        meter = recording.removeFromTop(14).withTrimmedLeft(120);
        recording.removeFromTop(10);
        offset.setBounds(recording.removeFromRight(96));
        auto actions = recording.removeFromTop(28);
        listen.setBounds(actions.removeFromLeft(110));
        actions.removeFromLeft(8);
        measure.setBounds(actions.removeFromLeft(170));
        actions.removeFromLeft(8);
        forget.setBounds(actions.removeFromLeft(80));
        recording.removeFromTop(6);
        facts_area = recording;
        area.removeFromTop(gap);
        display = area.removeFromTop(48);
        area.removeFromTop(gap);
        auto buttons = area.removeFromTop(30);
        apply_button.setBounds(buttons.removeFromRight(110));
        buttons.removeFromRight(8);
        revert.setBounds(buttons.removeFromRight(110));
        driver.setBounds(buttons.removeFromLeft(190));
    }
    void paintOverChildren(juce::Graphics& g) override {
        const auto& p = theme.colors;
        for (const auto& [name, bounds] : labels) text(g, name, bounds, p.ink);
        text(g, "Level", meter.withX(meter.getX() - 120).withWidth(110), p.ink);
        const auto inputs = std::min<int>(meters, static_cast<int>(transport.input_count()));
        for (int i = 0; i < inputs; ++i) {
            // One LED for each input: dark, signal, loud and clipped.
            const auto level = levels[static_cast<std::size_t>(i)];
            const auto led = juce::Rectangle<float>(12, 12).withPosition(static_cast<float>(meter.getX() + i * 42), static_cast<float>(meter.getY() + 1));
            g.setColour(level >= 0.99f ? p.danger : level >= 0.5f ? p.focus : level >= 0.003f ? p.meter.withAlpha(0.45f + std::min(0.55f, level)) : p.grid);
            g.fillEllipse(led);
            text(g, juce::String(i + 1), {meter.getX() + i * 42 + 16, meter.getY(), 22, 14}, p.muted, 11);
        }
        if (!inputs) text(g, "Opens when you arm a track or choose a device here", meter, p.muted, 12);
        const auto milliseconds = [this](std::int64_t frames) {
            auto* active = transport.manager.getCurrentAudioDevice();
            const auto hertz = active ? active->getCurrentSampleRate() : 48000.0;
            return juce::String(frames) + " frames, " + juce::String(1000.0 * static_cast<double>(frames) / hertz, 1) + " ms";
        };
        auto lines = facts_area;
        if (transport.input_count()) {
            text(g, "Round trip reported by the driver: " + milliseconds(transport.reported_round_trip()), lines.removeFromTop(18), p.muted, 12);
            text(g, transport.probe_message.isNotEmpty() ? transport.probe_message
                    : transport.measured_round_trip ? "Measured: " + milliseconds(*transport.measured_round_trip) + ". In use"
                    : juce::String("Not measured. Many drivers leave their converters out"), lines.removeFromTop(18), p.muted, 12);
        }
        text(g, "Offset", {offset.getX(), offset.getY() - 14, offset.getWidth(), 14}, p.ink, 12, false, juce::Justification::centred);
        g.setColour(p.backdrop);
        g.fillRoundedRectangle(display.toFloat(), 4);
        g.setColour(p.line);
        g.drawRoundedRectangle(display.toFloat().reduced(0.5f), 4, 1);
        const auto lit = error ? p.danger : staged ? p.focus : transport.manager.getCurrentAudioDevice() ? p.meter : p.muted;
        g.setColour(lit);
        g.fillEllipse(juce::Rectangle<float>(7, 7).withCentre({static_cast<float>(display.getX()) + 15, static_cast<float>(display.getCentreY())}));
        g.setColour(error ? p.danger : p.ink);
        g.setFont(font(12));
        g.drawFittedText(summary(), display.withTrimmedLeft(28).withTrimmedRight(10).reduced(0, 4), juce::Justification::centredLeft, 2, 0.9f);
    }

private:
    static constexpr int default_channels = 1, first_pair = 100, first_mono = 1000, unused_input = 1;
    static constexpr int input_height = 196;
    static constexpr std::size_t meters = 8;

    // Shows what is in use and forgets everything that waits.
    void load() {
        auto& manager = transport.manager;
        const auto setup = manager.getAudioDeviceSetup();
        staged = defaults = error = false;
        message.clear();
        fill_systems(manager.getCurrentAudioDeviceType());
        device.clear(juce::dontSendNotification);
        if (auto* type = find_type(backend.getText())) {
            fill_devices(*type, setup.outputDeviceName);
            fill_inputs(*type, transport.input_count() ? setup.inputDeviceName : juce::String());
        }
        forget_format();
        if (auto* active = manager.getCurrentAudioDevice()) {
            channels.clear(juce::dontSendNotification);
            channels.addItem("Default channels", default_channels);
            auto chosen = default_channels;
            const auto names = active->getOutputChannelNames();
            const auto offer = [&](const juce::String& name, int id, int first, int count) {
                channels.addItem(name, id);
                juce::BigInteger bits;
                bits.setRange(first, count, true);
                if (!setup.useDefaultOutputChannels && bits == setup.outputChannels) chosen = id;
            };
            for (int i = 0; i + 1 < names.size(); i += 2) offer(names[i] + " + " + names[i + 1], first_pair + i, i, 2);
            for (int i = 0; i < names.size(); ++i) offer(names[i] + " (mono)", first_mono + i, i, 1);
            channels.setSelectedId(chosen, juce::dontSendNotification);
            for (auto value : active->getAvailableSampleRates()) rate.addItem(juce::String(value, 0), rate.getNumItems() + 1);
            for (auto value : active->getAvailableBufferSizes()) buffer.addItem(juce::String(value), buffer.getNumItems() + 1);
            rate.setText(juce::String(active->getCurrentSampleRate(), 0), juce::dontSendNotification);
            buffer.setText(juce::String(active->getCurrentBufferSizeSamples()), juce::dontSendNotification);
        }
        if (multicore_enabled) multicore->lamp.setToggleState(multicore_enabled(), juce::dontSendNotification);
        update();
    }

    void stage_system() {
        auto* type = find_type(backend.getText());
        if (!type) return;
        if (type->getTypeName() == transport.manager.getCurrentAudioDeviceType() && transport.manager.getCurrentAudioDevice()) return load();
        fill_devices(*type);
        fill_inputs(*type, input.getSelectedId() > unused_input ? transport.input_beside(*type, device.getText()) : juce::String());
        forget_format();
        stage();
    }
    void stage_device() {
        if (in_use()) return load();
        // One device for both keeps one clock, so the input follows.
        if (auto* type = find_type(backend.getText()); type && input.getSelectedId() > unused_input)
            fill_inputs(*type, transport.input_beside(*type, device.getText()));
        forget_format();
        stage();
    }
    void stage(bool to_defaults = false) {
        staged = true;
        defaults = to_defaults;
        say(to_defaults ? "Press Apply to go back to the default device. Playback stops"
                        : "Press Apply to use these choices. Playback stops", false);
        update();
    }

    void apply() {
        auto& manager = transport.manager;
        const auto before = manager.createStateXml(); // Empty while KJ follows the default device.
        const auto system = manager.getCurrentAudioDeviceType();
        const auto wanted = backend.getText();
        const bool to_defaults = defaults;
        juce::XmlElement choice("DEVICESETUP");
        choice.setAttribute("deviceType", wanted);
        choice.setAttribute("audioOutputDeviceName", device.getText());
        if (rate.getSelectedId()) choice.setAttribute("audioDeviceRate", rate.getText().getDoubleValue());
        if (buffer.getSelectedId()) choice.setAttribute("audioDeviceBufferSize", buffer.getText().getIntValue());
        if (const auto id = channels.getSelectedId(); id >= first_pair) {
            juce::BigInteger bits;
            bits.setRange(id >= first_mono ? id - first_mono : id - first_pair, id >= first_mono ? 1 : 2, true);
            choice.setAttribute("audioDeviceOutChans", bits.toString(2));
        }
        const bool had_inputs = transport.uses_inputs(), wants_inputs = !to_defaults && input.getSelectedId() > unused_input;
        if (wants_inputs) {
            juce::BigInteger bits;
            bits.setRange(0, static_cast<int>(max_recording_input), true);
            choice.setAttribute("audioInputDeviceName", input.getText());
            choice.setAttribute("audioDeviceInChans", bits.toString(2));
        }
        transport.stop();
        const auto open = [this, &manager](const juce::String& type, const juce::XmlElement* state, bool inputs) {
            transport.use_inputs(inputs);
            const auto wanted_inputs = inputs ? static_cast<int>(max_recording_input) : 0;
            // Changing the type first closes a device of another system, even one with the same name.
            manager.setCurrentAudioDeviceType(type, false);
            return state ? manager.initialise(wanted_inputs, 2, state, false) : manager.initialiseWithDefaultDevices(wanted_inputs, 2);
        };
        auto failure = open(wanted, to_defaults ? nullptr : &choice, wants_inputs);
        if (failure.isEmpty() && !manager.getCurrentAudioDevice()) failure = "The device did not open";
        if (failure.isNotEmpty()) {
            open(system, before.get(), had_inputs);
            load();
            const auto reason = failure.replaceCharacters("\r\n", "  ").trim();
            say((to_defaults ? juce::String("The default device") : choice.getStringAttribute("audioOutputDeviceName")) + " did not open: " +
                    reason + (manager.getCurrentAudioDevice() ? ". KJ went back to the previous device" : ""), true);
            return;
        }
        load();
        if (changed) changed();
    }

    juce::AudioIODeviceType* find_type(const juce::String& name) const {
        for (auto* type : transport.manager.getAvailableDeviceTypes()) if (type->getTypeName() == name) return type;
        return nullptr;
    }
    juce::AudioIODeviceType* default_type() const {
        for (auto* type : transport.manager.getAvailableDeviceTypes()) if (!type->getDeviceNames(false).isEmpty()) return type;
        return nullptr;
    }
    bool in_use() const {
        return transport.manager.getCurrentAudioDevice() && backend.getText() == transport.manager.getCurrentAudioDeviceType() &&
               device.getText() == transport.manager.getAudioDeviceSetup().outputDeviceName;
    }
    void fill_systems(const juce::String& chosen) {
        backend.clear(juce::dontSendNotification);
        for (auto* type : transport.manager.getAvailableDeviceTypes()) backend.addItem(type->getTypeName(), backend.getNumItems() + 1);
        backend.setText(chosen, juce::dontSendNotification);
    }
    void fill_devices(const juce::AudioIODeviceType& type, const juce::String& chosen = {}) {
        const auto names = type.getDeviceNames(false);
        device.clear(juce::dontSendNotification);
        for (const auto& name : names) device.addItem(name, device.getNumItems() + 1);
        device.setTextWhenNoChoicesAvailable("No output device");
        if (chosen.isNotEmpty()) device.setText(chosen, juce::dontSendNotification);
        else if (!names.isEmpty()) device.setSelectedItemIndex(std::max(0, type.getDefaultDeviceIndex(false)), juce::dontSendNotification);
    }
    void fill_inputs(juce::AudioIODeviceType& type, const juce::String& chosen) {
        input.clear(juce::dontSendNotification);
        input.addItem("Not in use", unused_input);
        // A driver with one name for both directions, such as ASIO, records from the device that plays.
        const auto names = type.hasSeparateInputsAndOutputs() ? type.getDeviceNames(true) : juce::StringArray{device.getText()};
        for (const auto& name : names) if (name.isNotEmpty()) input.addItem(name, input.getNumItems() + 1);
        const auto found = names.indexOf(chosen);
        input.setSelectedId(chosen.isNotEmpty() && found >= 0 ? found + unused_input + 1 : unused_input, juce::dontSendNotification);
    }
    // Channels, rates and sizes are known only once the device is open.
    void forget_format() {
        for (auto* box : {&channels, &rate, &buffer}) {
            box->clear(juce::dontSendNotification);
            box->setTextWhenNothingSelected("Set by the device");
            box->setTextWhenNoChoicesAvailable("Set by the device");
        }
    }
    void say(const juce::String& text, bool is_error) {
        message = text;
        error = is_error && text.isNotEmpty();
        repaint();
    }
    void update() {
        for (auto* box : {&backend, &device, &channels, &input, &rate, &buffer}) box->setEnabled(box->getNumItems() > 0);
        auto* active = transport.manager.getCurrentAudioDevice();
        driver.setVisible(!staged && active && active->hasControlPanel());
        // Without a device, Apply tries the shown one again.
        apply_button.setEnabled((staged || !active) && device.getText().isNotEmpty());
        revert.setEnabled(staged);
        repaint();
    }
    // Another part of KJ or the system changed the device, or one was connected.
    void changeListenerCallback(juce::ChangeBroadcaster*) override {
        if (!staged && !error) load();
        else repaint();
    }

    Transport& transport;
    std::function<void()> changed;
    std::function<void()> timing_changed;
    std::function<bool()> multicore_enabled;
    std::function<void(bool)> multicore_changed;
    std::unique_ptr<SettingsSwitch> multicore;
    juce::ComboBox backend, device, channels, input, rate, buffer, listen;
    juce::TextButton measure{"Measure with a Cable"}, forget{"Forget"};
    DeviceKnob offset;
    juce::Rectangle<int> meter, facts_area;
    std::array<float, meters> levels{};
    std::tuple<std::int64_t, std::int64_t, std::optional<std::int64_t>, unsigned, bool, juce::String> shown_facts{-1, 0, {}, 0, false, {}};
    juce::TextButton driver{"Driver Control Panel..."}, apply_button{"Apply"}, revert{"Revert"};
    std::vector<std::pair<juce::String, juce::Rectangle<int>>> labels;
    juce::Rectangle<int> display;
    juce::String message;
    bool staged{}, defaults{}, error{};
};

} // namespace kj::ui
