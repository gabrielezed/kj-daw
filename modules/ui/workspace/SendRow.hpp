#pragma once

#include "../components/LampButton.hpp"
#include "../core/WorkspaceState.hpp"
#include "../inspector/DeviceControl.hpp"

namespace kj::ui {

// One send of a track: its switch, its destination and a level knob. The signal path also edits the destination and
// the side of the fader, and removes the send. A mixer strip names them. Rows are kept and reused for another send, so
// that an edit never destroys the control that made it.
class SendRow final : public juce::Component, public juce::SettableTooltipClient {
public:
    static constexpr int full_height = 30, strip_height = 26;

    SendRow(WorkspaceState& workspace, Theme& appearance, bool editable)
        : enabled(appearance), pre(appearance, "PRE", "Take the signal before the fader, pan and their automation. Mute and solo still silence it."),
          state(workspace), theme(appearance), full(editable) {
        enabled.setTitle("Send on");
        enabled.setTooltip("Switch this send on or off");
        enabled.onClick = [this] { submit(SetSendEnabled{send.id, enabled.getToggleState()}, base); };
        addAndMakeVisible(enabled);
        level.setTitle("Send level");
        level.setWantsKeyboardFocus(true);
        level.setRange(silent_gain / 100.0, max_gain / 100.0, 0.01);
        level.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
        level.setMouseDragSensitivity(160);
        level.setDoubleClickReturnValue(true, 0);
        level.setTextBoxStyle(full ? juce::Slider::TextBoxRight : juce::Slider::NoTextBox, false, 46, 20);
        level.textFromValueFunction = [](double value) { return gain_text(value); };
        level.valueFromTextFunction = [](const juce::String& value) {
            return value.containsIgnoreCase("inf") ? silent_gain / 100.0 : value.getDoubleValue();
        };
        level.updateText();
        level.setTooltip("Send level in dB. Drag up or down, double-click for 0 dB.");
        // A drag is heard at once and commits one transaction at the end.
        level.onDragStart = [this] {
            gesture = Gesture{send.id, base, state.generation};
            cancelled = false;
        };
        level.onValueChange = [this] {
            const Command edit = command();
            if (!gesture) submit(edit, base);
            else if (!cancelled && gesture->send == send.id && preview) preview(&edit);
            repaint();
        };
        level.onDragEnd = [this] {
            const auto prior = gesture;
            gesture.reset();
            if (!prior) return;
            if (cancelled || prior->send != send.id || prior->generation != state.generation) show();
            else submit(command(), prior->base);
            if (preview) preview(nullptr);
        };
        addAndMakeVisible(level);
        if (!full) return;
        destination.setTitle("Send destination");
        destination.onChange = [this] {
            const auto index = destination.getSelectedItemIndex();
            if (index >= 0) submit(SetSendDestination{send.id, targets.at(static_cast<std::size_t>(index))}, base);
        };
        pre.setTitle("Pre-fader send");
        pre.onClick = [this] { submit(SetSendPre{send.id, !pre.getToggleState()}, base); };
        remove.setTitle("Remove send");
        remove.setTooltip("Remove this send");
        remove.onClick = [this] { submit(RemoveSend{send.id}, base); };
        for (auto* child : std::array<juce::Component*, 3>{&destination, &pre, &remove}) addAndMakeVisible(child);
    }

    ~SendRow() override {
        if (gesture && preview) preview(nullptr);
    }

    // Escape abandons the drag: the level returns and nothing commits.
    bool keyPressed(const juce::KeyPress& key) override {
        if (key != juce::KeyPress::escapeKey || !gesture || cancelled) return false;
        cancelled = true;
        if (preview) preview(nullptr);
        show();
        return true;
    }

    void refresh(const Track& track, const Send& item) {
        send = item;
        base = state.view.revision;
        const auto& groups = state.view.project->groups;
        const auto target = std::ranges::find(groups, send.destination, &Group::id);
        name = target == groups.end() ? juce::String() : juce::String(target->name);
        if (full) {
            destination.clear(juce::dontSendNotification);
            targets.clear();
            for (const auto& group : groups) {
                if (group.id != send.destination && find_send(track, group.id)) continue;
                targets.push_back(group.id);
                destination.addItem(juce::String(group.name), static_cast<int>(targets.size()));
                if (group.id == send.destination) destination.setSelectedId(static_cast<int>(targets.size()), juce::dontSendNotification);
            }
            destination.setTooltip(name);
            pre.setToggleState(send.pre, juce::dontSendNotification);
        } else {
            level.setTooltip("Send to " + name + (send.pre ? ", before the fader" : ", after the fader") +
                             ". Drag up or down, double-click for 0 dB.");
            setTooltip("Send to " + name + ". Click to go to its strip.");
        }
        level.setTitle("Send level to " + name);
        enabled.setToggleState(send.enabled, juce::dontSendNotification);
        level.setAlpha(send.enabled ? 1.0f : 0.45f);
        if (!gesture) show();
    }

    void resized() override {
        auto area = getLocalBounds();
        enabled.setBounds(area.removeFromLeft(full ? 22 : 19));
        if (!full) {
            level.setBounds(area.removeFromRight(24).reduced(0, 1));
            label = area.withTrimmedLeft(1);
            return;
        }
        area = area.reduced(0, 3);
        remove.setBounds(area.removeFromRight(22));
        level.setBounds(area.removeFromRight(76).expanded(0, 2));
        pre.setBounds(area.removeFromRight(50));
        destination.setBounds(area.withTrimmedRight(3).withTrimmedLeft(2));
    }

    void mouseMove(const juce::MouseEvent& event) override {
        setMouseCursor(leads(event.getPosition()) ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    }
    void mouseUp(const juce::MouseEvent& event) override {
        if (leads(event.getPosition()) && event.mouseWasClicked()) follow(send.destination);
    }

    void paint(juce::Graphics& g) override {
        if (full) return;
        auto area = label;
        text(g, name, area.removeFromTop(area.getHeight() / 2 + 1), send.enabled ? theme.colors.ink : theme.colors.muted, 11, true);
        text(g, (send.pre ? "PRE " : "") + gain_text(level.getValue()), area, send.pre ? theme.colors.accent : theme.colors.muted, 10, false);
    }

    LedToggle enabled;
    juce::Slider level{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox};
    juce::ComboBox destination;
    LampButton pre;
    juce::TextButton remove{"x"};
    std::function<void(Command, Revision)> apply;
    std::function<void(GroupId)> follow; // A click on the name of the destination in a mixer strip.
    std::function<void(const Command*)> preview;

private:
    struct Gesture {
        SendId send;
        Revision base;
        std::uint64_t generation;
    };
    WorkspaceState& state;
    Theme& theme;
    const bool full;
    Send send{};
    Revision base{};
    juce::String name;
    std::vector<GroupId> targets;
    std::optional<Gesture> gesture;
    bool cancelled{};
    juce::Rectangle<int> label;

    static juce::String gain_text(double value) { return value < min_gain / 100.0 ? juce::String("-inf") : juce::String(value, 1); }
    bool leads(juce::Point<int> point) const { return !full && follow && label.contains(point); }
    Command command() const { return SetSendGain{send.id, static_cast<int>(std::lround(100 * level.getValue()))}; }
    void submit(Command edit, Revision at) { if (apply) apply(std::move(edit), at); }
    void show() {
        level.setValue(send.gain / 100.0, juce::dontSendNotification);
        repaint();
    }
};

} // namespace kj::ui
