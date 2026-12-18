#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../transport/Transport.hpp"
#include "SignalPath.hpp"

namespace kj::ui {

class Mixer final : public juce::Component {
    class Strip final : public juce::Component {
    public:
        Strip(Mixer& workspace, TrackId track, bool bus = false) : id(track), mixer(workspace), is_group(bus) {
            addAndMakeVisible(name);
            name.onClick = [this] {
                if (is_group) { mixer.path.inspect(group); return; }
                if (id.value == 0) return;
                mixer.path.follow_track();
                mixer.state.selection.choose(id, {}, false);
                mixer.state.selection.piano = false;
                mixer.state.publish();
            };
            const bool is_master = id.value == 0 && !is_group;
            name.setVisible(!is_master);
            gain.setTitle(is_master ? "Master gain" : is_group ? "Group gain" : "Track gain");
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
            bind(gain, gain_gesture, [this, track](double value) -> Command {
                if (is_group) return SetGroupGain{group, static_cast<int>(std::lround(100 * value))};
                const auto db = static_cast<int>(std::lround(100 * value));
                if (track.value == 0) return SetMasterGain{db};
                return SetTrackGain{track, db};
            });
            if (is_master || is_group) return;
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

        void title(const juce::String& full) {
            name.setButtonText(full.length() > 18 ? full.substring(0, 17) + "…" : full);
            name.setTitle(full);
            name.setTooltip(full);
        }

        void refresh_group(const Group& item) {
            if (group != item.id) {
                held = {};
                reading = {};
            }
            group = item.id;
            title("Bus / " + juce::String(item.name));
            name.setToggleState(mixer.path.group() == group, juce::dontSendNotification);
            if (!gain_gesture) gain.setValue(item.gain / 100.0, juce::dontSendNotification);
        }

        void refresh(const Track* track, int master_gain) {
            title(track ? juce::String(track->name) : "Master");
            name.setToggleState(track && mixer.state.selection.track == id, juce::dontSendNotification);
            if (!gain_gesture)
                gain.setValue((track ? track->mix.gain : master_gain) / 100.0, juce::dontSendNotification);
            if (track) {
                instrument.setButtonText(juce::String(device_label(mixer.state.devices, track->instrument)));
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
            if (id.value == 0 && !is_group)
                text(g, "Master", getLocalBounds().reduced(6, 4).removeFromTop(25), p.ink, 13, true,
                     juce::Justification::centred);
            const auto display = [&](float level, float high, juce::Rectangle<int> r) {
                const auto db = level > 0 ? 20 * std::log10(level) : -60.0f;
                const auto height = static_cast<int>(std::lround(
                    std::clamp((db + 60) / 60, 0.0f, 1.0f) * static_cast<float>(r.getHeight())));
                g.setColour(p.well);
                g.fillRect(r);
                g.setColour(level > 1 ? p.danger : p.accent);
                const auto top = r.getY();
                const auto bottom = r.getBottom();
                g.fillRect(r.removeFromBottom(height));
                if (high > 0.001f) {
                    const auto y = top + static_cast<int>(std::clamp(-std::log10(high) / 3.0f, 0.0f, 1.0f) *
                                                         static_cast<float>(bottom - top));
                    g.setColour(high > 1 ? p.danger : p.ink);
                    g.fillRect(r.getX(), y, r.getWidth(), 2);
                }
            };
            auto box = meters;
            auto scale = box.removeFromRight(18);
            scale.removeFromBottom(15);
            for (const int db : {0, -12, -24, -36, -48, -60}) {
                const auto y = scale.getY() - db * scale.getHeight() / 60;
                text(g, juce::String(db), {scale.getX(), y - 6, 18, 12}, p.muted, 9, false, juce::Justification::centred);
            }
            auto labels = box.removeFromBottom(15);
            const auto meter_width = box.getWidth() / 2;
            display(reading.peak.left, held.left, box.removeFromLeft(meter_width).reduced(2, 0));
            display(reading.peak.right, held.right, box.reduced(2, 0));
            text(g, "L", labels.removeFromLeft(meter_width), p.muted, 10, false, juce::Justification::centred);
            text(g, "R", labels, p.muted, 10, false, juce::Justification::centred);
            if (id.value == 0 && reading.clipping)
                text(g, "Clipping", getLocalBounds().removeFromBottom(24), p.danger, 12, true,
                     juce::Justification::centred);
        }

        void tick(const Transport& transport) {
            reading = transport.meter(id, group);
            const auto now = juce::Time::getMillisecondCounterHiRes();
            const auto hold = [now](float level, float& peak, double& until) {
                if (level >= peak || now >= until) {
                    peak = level;
                    until = now + 750.0;
                }
            };
            hold(reading.peak.left, held.left, left_until);
            hold(reading.peak.right, held.right, right_until);
            repaint();
        }

        const TrackId id;

    private:
        Mixer& mixer;
        bool is_group{};
        GroupId group{};
        juce::TextButton name, instrument, mute{"Mute"}, solo{"Solo"};
        juce::Slider gain{juce::Slider::LinearVertical, juce::Slider::TextBoxBelow},
            pan{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
        std::optional<Revision> gain_gesture, pan_gesture;
        juce::Rectangle<int> meters;
        Transport::MeterReading reading{};
        StereoLevel held{};
        double left_until{}, right_until{};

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
        addChildComponent(bus);
        addAndMakeVisible(path);
        path.apply = [this](Command command, Revision base) { commit(std::move(command), base); };
        path.changed = [this] { refresh(); };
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
        path.refresh();
        const auto selected = path.group();
        if (selected.value) pinned = selected;
        const auto item = std::ranges::find(project.groups, pinned, &Group::id);
        bus.setVisible(!project.groups.empty());
        if (!project.groups.empty()) {
            const auto& group = item == project.groups.end() ? project.groups.front() : *item;
            pinned = group.id;
            bus.refresh_group(group);
        }
        resized();
    }

    void resized() override {
        auto area = getLocalBounds();
        master.setBounds(area.removeFromRight(width));
        if (bus.isVisible()) bus.setBounds(area.removeFromRight(width));
        path.setBounds(area.removeFromLeft(std::clamp(area.getWidth() - width, 260, 340)));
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
        if (bus.isVisible()) bus.tick(transport);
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
    SignalPath path{state};
    GroupId pinned{};
    Strip master{*this, {}}, bus{*this, {}, true};
    std::vector<std::unique_ptr<Strip>> strips;

    void commit(Command command, Revision base) {
        try { state.commit(std::span(&command, 1), base); }
        catch (const std::exception& e) { if (report) report(e.what()); }
        refresh();
    }
};

} // namespace kj::ui
