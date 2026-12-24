#pragma once

#include "SettingsPanel.hpp"
#include "../transport/Transport.hpp"

namespace kj::ui {

// The audio system, device and format of this computer. Choices wait for Apply, because opening a device stops the
// sound. A device that does not open leaves the previous one in use.
class AudioSettings final : public SettingsSection, private juce::ChangeListener {
public:
    AudioSettings(Theme& appearance, Transport& playback, std::function<void()> on_change)
        : SettingsSection(appearance, "Audio"), transport(playback), changed(std::move(on_change)) {
        const auto add = [this](juce::ComboBox& box, const char* name, const char* words) {
            box.setTitle(name);
            back.addAndMakeVisible(box);
            entries.push_back({name, words, {&box}});
        };
        add(backend, "Audio system", "wasapi directsound asio alsa jack driver");
        add(device, "Output device", "speakers headphones interface sound card");
        add(channels, "Output channels", "stereo mono pair");
        add(rate, "Sample rate", "khz hz frequency");
        add(buffer, "Buffer size", "latency delay samples");
        backend.onChange = [this] { stage_system(); };
        device.onChange = [this] { stage_device(); };
        for (auto* box : {&channels, &rate, &buffer}) box->onChange = [this] { stage(); };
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
        preferred_height = 158 + gap + 78 + gap + 48 + gap + 30;
        apply_theme();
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
        const auto* type = default_type();
        if (!type) return;
        fill_systems(type->getTypeName());
        fill_devices(*type);
        forget_format();
        defaults = true;
        stage(true);
    }
    void apply_theme() override {
        apply_button.setColour(juce::TextButton::buttonColourId, theme.colors.accent);
        apply_button.setColour(juce::TextButton::textColourOffId, theme.colors.well);
        repaint();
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
    static constexpr int default_channels = 1, first_pair = 100, first_mono = 1000;

    // Shows what is in use and forgets everything that waits.
    void load() {
        auto& manager = transport.manager;
        const auto setup = manager.getAudioDeviceSetup();
        staged = defaults = error = false;
        message.clear();
        fill_systems(manager.getCurrentAudioDeviceType());
        device.clear(juce::dontSendNotification);
        if (const auto* type = find_type(backend.getText())) fill_devices(*type, setup.outputDeviceName);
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
        update();
    }

    void stage_system() {
        const auto* type = find_type(backend.getText());
        if (!type) return;
        if (type->getTypeName() == transport.manager.getCurrentAudioDeviceType() && transport.manager.getCurrentAudioDevice()) return load();
        fill_devices(*type);
        forget_format();
        stage();
    }
    void stage_device() {
        if (in_use()) return load();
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
        transport.stop();
        const auto open = [&manager](const juce::String& type, const juce::XmlElement* state) {
            // Changing the type first closes a device of another system, even one with the same name.
            manager.setCurrentAudioDeviceType(type, false);
            return state ? manager.initialise(0, 2, state, false) : manager.initialiseWithDefaultDevices(0, 2);
        };
        auto failure = open(wanted, to_defaults ? nullptr : &choice);
        if (failure.isEmpty() && !manager.getCurrentAudioDevice()) failure = "The device did not open";
        if (failure.isNotEmpty()) {
            open(system, before.get());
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
        for (auto* box : {&backend, &device, &channels, &rate, &buffer}) box->setEnabled(box->getNumItems() > 0);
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
    juce::ComboBox backend, device, channels, rate, buffer;
    juce::TextButton driver{"Driver Control Panel..."}, apply_button{"Apply"}, revert{"Revert"};
    std::vector<std::pair<juce::String, juce::Rectangle<int>>> labels;
    juce::Rectangle<int> display;
    juce::String message;
    bool staged{}, defaults{}, error{};
};

} // namespace kj::ui
