#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../transport/Transport.hpp"

namespace kj::ui {

class Mixer final : public juce::Component {
    class Strip final : public juce::Component {
    public:
        Strip(Mixer& workspace, TrackId track) : id(track), mixer(workspace) {
            addAndMakeVisible(name);
            name.onClick = [this] {
                if (id.value == 0) return;
                mixer.state.selection.choose(id, {}, false);
                mixer.state.selection.piano = false;
                mixer.state.publish();
            };
            const bool is_master = id.value == 0;
            name.setVisible(!is_master);
            gain.setTitle(is_master ? "Master gain" : "Track gain");
            gain.setWantsKeyboardFocus(true);
            gain.setRange(silent_gain / 100.0, max_gain / 100.0, 0.01);
            gain.setDoubleClickReturnValue(true, 0);
            gain.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 70, 22);
            gain.textFromValueFunction = [](double value) -> juce::String {
                if (value < min_gain / 100.0) return "-inf dB";
                return juce::String(value, 2) + " dB";
            };
            gain.valueFromTextFunction = [](const juce::String& value) {
                return value.containsIgnoreCase("inf") ? silent_gain / 100.0 : value.getDoubleValue();
            };
            addAndMakeVisible(gain);
            bind(gain, gain_gesture, [track](double value) -> Command {
                const auto db = static_cast<int>(std::lround(100 * value));
                if (track.value == 0) return SetMasterGain{db};
                return SetTrackGain{track, db};
            });
            if (is_master) return;
            pan.setTitle("Track pan");
            pan.setWantsKeyboardFocus(true);
            pan.setRange(-100, 100, 0.1);
            pan.setTextValueSuffix("%");
            pan.setDoubleClickReturnValue(true, 0);
            pan.setTextBoxStyle(juce::Slider::TextBoxRight, false, 58, 22);
            bind(pan, pan_gesture, [track](double value) -> Command {
                return SetTrackPan{track, static_cast<int>(std::lround(value * 10))};
            });
            instrument.onClick = [this] { if (mixer.edit_instrument) mixer.edit_instrument(id); };
            mute.setClickingTogglesState(true);
            solo.setClickingTogglesState(true);
            mute.onClick = [this] { mixer.commit(SetTrackMute{id, mute.getToggleState()}, mixer.state.view.revision); };
            solo.onClick = [this] { mixer.commit(SetTrackSolo{id, solo.getToggleState()}, mixer.state.view.revision); };
            for (juce::Component* control : std::array<juce::Component*, 4>{&instrument, &pan, &mute, &solo})
                addAndMakeVisible(control);
        }

        void refresh(const Track* track, int master_gain) {
            name.setButtonText(track ? juce::String(track->name) : "Master");
            name.setToggleState(track && mixer.state.selection.track == id, juce::dontSendNotification);
            if (!gain_gesture)
                gain.setValue((track ? track->mix.gain : master_gain) / 100.0, juce::dontSendNotification);
            if (track) {
                instrument.setButtonText(track->instrument.type == InstrumentType::poly_synth ? "Poly Synth" : "Reference Sine");
                if (!pan_gesture) pan.setValue(track->mix.pan / 10.0, juce::dontSendNotification);
                mute.setToggleState(track->mix.mute, juce::dontSendNotification);
                solo.setToggleState(track->mix.solo, juce::dontSendNotification);
            }
            repaint();
        }

        void resized() override {
            auto area = getLocalBounds().reduced(6, 4);
            name.setBounds(area.removeFromTop(25));
            area.removeFromTop(4);
            if (id.value != 0) {
                instrument.setBounds(area.removeFromTop(24));
                auto switches = area.removeFromBottom(24);
                mute.setBounds(switches.removeFromLeft(switches.getWidth() / 2).reduced(1, 0));
                solo.setBounds(switches.reduced(1, 0));
                pan.setBounds(area.removeFromBottom(24));
            } else {
                area.removeFromBottom(24);
            }
            gain.setBounds(area.removeFromLeft(76));
            meters = area.reduced(8, 6);
        }

        void paint(juce::Graphics& g) override {
            const auto& p = mixer.theme.colors;
            g.fillAll(p.panel);
            g.setColour(p.line);
            g.drawRect(getLocalBounds());
            if (id.value == 0)
                text(g, "Master", getLocalBounds().reduced(6, 4).removeFromTop(25), p.ink, 13, true,
                     juce::Justification::centred);
            const auto display = [&](float level, juce::Rectangle<int> r) {
                const auto db = level > 0 ? 20 * std::log10(level) : -60.0f;
                const auto height = static_cast<int>(std::lround(
                    std::clamp((db + 60) / 60, 0.0f, 1.0f) * static_cast<float>(r.getHeight())));
                g.setColour(p.well);
                g.fillRect(r);
                g.setColour(level > 1 ? p.danger : p.accent);
                g.fillRect(r.removeFromBottom(height));
            };
            auto box = meters;
            auto labels = box.removeFromBottom(15);
            const auto meter_width = box.getWidth() / 2;
            display(reading.peak.left, box.removeFromLeft(meter_width).reduced(2, 0));
            display(reading.peak.right, box.reduced(2, 0));
            text(g, "L", labels.removeFromLeft(meter_width), p.muted, 10, false, juce::Justification::centred);
            text(g, "R", labels, p.muted, 10, false, juce::Justification::centred);
            if (id.value == 0 && reading.clipping)
                text(g, "Clipping", getLocalBounds().removeFromBottom(24), p.danger, 12, true,
                     juce::Justification::centred);
        }

        void tick(const Transport& transport) {
            reading = transport.meter(id);
            repaint();
        }

        const TrackId id;

    private:
        Mixer& mixer;
        juce::TextButton name, instrument, mute{"Mute"}, solo{"Solo"};
        juce::Slider gain{juce::Slider::LinearVertical, juce::Slider::TextBoxBelow},
            pan{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
        std::optional<Revision> gain_gesture, pan_gesture;
        juce::Rectangle<int> meters;
        Transport::MeterReading reading{};

        void bind(juce::Slider& slider, std::optional<Revision>& gesture, auto command) {
            slider.onDragStart = [this, &gesture] { gesture = mixer.state.view.revision; };
            slider.onValueChange = [this, &slider, &gesture, command] {
                if (!gesture) mixer.commit(command(slider.getValue()), mixer.state.view.revision);
            };
            slider.onDragEnd = [this, &slider, &gesture, command] {
                if (!gesture) return;
                const auto base = *gesture;
                gesture.reset();
                mixer.commit(command(slider.getValue()), base);
            };
        }
    };

public:
    Mixer(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Mixer");
        scroll.setTitle("Mixer tracks");
        addAndMakeVisible(scroll);
        scroll.setViewedComponent(&channels, false);
        scroll.setScrollBarsShown(false, true, false, true);
        addAndMakeVisible(master);
    }

    void refresh() {
        const auto& project = *state.view.project;
        if (!std::ranges::equal(strips, project.tracks, [](const auto& strip, const Track& track) {
                return strip->id == track.id;
            })) {
            strips.clear();
            strips.reserve(project.tracks.size());
            for (const auto& track : project.tracks) {
                auto& strip = strips.emplace_back(std::make_unique<Strip>(*this, track.id));
                channels.addAndMakeVisible(*strip);
                strip->sendLookAndFeelChange();
            }
            resized();
        }
        for (std::size_t i = 0; i < strips.size(); ++i) strips[i]->refresh(&project.tracks[i], 0);
        master.refresh(nullptr, project.master_gain);
    }

    void resized() override {
        auto area = getLocalBounds();
        master.setBounds(area.removeFromRight(width));
        scroll.setBounds(area);
        const auto height = std::max(0, area.getHeight() - scroll.getScrollBarThickness());
        const auto length = static_cast<int>(strips.size()) * width;
        channels.setSize(std::max(length, area.getWidth()), height);
        for (std::size_t i = 0; i < strips.size(); ++i)
            strips[i]->setBounds(static_cast<int>(i) * width, 0, width, height);
    }

    void paint(juce::Graphics& g) override { g.fillAll(theme.colors.backdrop); }

    void tick(const Transport& transport) {
        const auto visible = scroll.getViewArea();
        const auto first = static_cast<std::size_t>(std::max(0, visible.getX()) / width);
        const auto last = static_cast<std::size_t>(std::max(0, visible.getRight()) / width + 1);
        for (std::size_t i = first; i < std::min(last, strips.size()); ++i) strips[i]->tick(transport);
        master.tick(transport);
    }

    std::function<void(TrackId)> edit_instrument;
    std::function<void(const juce::String&)> report;

private:
    static constexpr int width = 145;
    WorkspaceState& state;
    Theme& theme;
    juce::Component channels;
    juce::Viewport scroll;
    Strip master{*this, {}};
    std::vector<std::unique_ptr<Strip>> strips;

    void commit(Command command, Revision base) {
        try { state.commit(std::span(&command, 1), base); }
        catch (const std::exception& e) { if (report) report(e.what()); }
        refresh();
    }
};

} // namespace kj::ui
