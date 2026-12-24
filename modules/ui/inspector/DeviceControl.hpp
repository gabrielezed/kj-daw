#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"

namespace kj::ui {

// Backdrop for grouped device controls: one titled panel per parameter group.
class ControlPanels final : public juce::Component {
public:
    struct Panel { juce::Rectangle<int> bounds; juce::String name; };
    static constexpr int header = 26;

    explicit ControlPanels(Theme& appearance) : theme(appearance) {}

    void paint(juce::Graphics& g) override {
        for (const auto& panel : panels) {
            const auto area = panel.bounds.toFloat();
            g.setColour(theme.colors.alternate);
            g.fillRoundedRectangle(area, 4.0f);
            g.setColour(theme.colors.line);
            g.drawRoundedRectangle(area.reduced(0.5f), 4.0f, 1.0f);
            // A title tab with a slanted edge, as on hardware-style plug-in panels.
            const auto width = static_cast<float>(juce::GlyphArrangement::getStringWidthInt(font(13, true), panel.name)) + 28.0f;
            juce::Path tab;
            tab.startNewSubPath(area.getX(), area.getY() + header);
            tab.lineTo(area.getX(), area.getY() + 4.0f);
            tab.quadraticTo(area.getX(), area.getY(), area.getX() + 4.0f, area.getY());
            tab.lineTo(area.getX() + width, area.getY());
            tab.lineTo(area.getX() + width + 12.0f, area.getY() + header);
            tab.closeSubPath();
            g.setColour(theme.colors.panel.interpolatedWith(theme.colors.ink, 0.08f));
            g.fillPath(tab);
            g.setColour(theme.colors.accent);
            g.fillRect(area.getX() + 1.0f, area.getY() + header - 2.0f, width + 10.0f, 2.0f);
            text(g, panel.name, panel.bounds.withHeight(header).withTrimmedLeft(10), theme.colors.ink, 13, true);
        }
    }

    std::vector<Panel> panels;

private:
    Theme& theme;
};

// MIDI note name with middle C (60) as C4.
inline juce::String note_name(int note) {
    static constexpr std::array names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return juce::String(names[static_cast<std::size_t>(note % 12)]) + juce::String(note / 12 - 1);
}

// A round LED switch for on/off parameters.
class LedToggle final : public juce::ToggleButton {
public:
    explicit LedToggle(Theme& appearance) : theme(appearance) { setWantsKeyboardFocus(true); }

    void paintButton(juce::Graphics& g, bool hover, bool) override {
        const bool compact = getHeight() < 60; // Only the lamp, for a row or a heading.
        const auto size = compact ? 14.0f : 22.0f;
        const auto led = juce::Rectangle<float>(size, size).withCentre({getWidth() / 2.0f, compact ? getHeight() / 2.0f : 26.0f});
        g.setColour(theme.colors.backdrop);
        g.fillEllipse(led.expanded(2.5f));
        if (getToggleState()) {
            g.setColour(theme.colors.accent.withAlpha(0.22f));
            g.fillEllipse(led.expanded(compact ? 3.0f : 6.0f));
            g.setGradientFill(juce::ColourGradient(theme.colors.accent.brighter(0.6f), led.getCentreX() - 3, led.getCentreY() - 4,
                                                   theme.colors.accent.darker(0.3f), led.getRight(), led.getBottom(), true));
        } else {
            const auto face = theme.colors.panel.interpolatedWith(theme.colors.ink, hover ? 0.2f : 0.1f);
            g.setGradientFill(juce::ColourGradient(face.brighter(0.15f), led.getCentreX(), led.getY(),
                                                   face.darker(0.25f), led.getCentreX(), led.getBottom(), false));
        }
        g.fillEllipse(led);
        g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
        g.drawEllipse(led, 1.0f);
        if (!compact) ui::text(g, getToggleState() ? "On" : "Off", {0, 44, getWidth(), 18}, theme.colors.muted, 11, false,
             juce::Justification::centred);
    }

private:
    Theme& theme;
};

// How a panel wants a numeric parameter to look. The LED and the menu follow from the descriptor.
enum class ControlLook {
    standard, // A knob with its value below.
    compact,  // A knob with its value to the right, for rows.
    fader,    // A vertical console fader with its value below.
};

// One device parameter as a knob, LED switch or option list, driven only by its descriptor.
struct DeviceControl {
    std::unique_ptr<juce::Component> component;
    std::function<void(const ParameterValue&)> update; // Shows a committed value without writing it back.
};

// A readable value: "120 Hz", "1.50 kHz", "-6.0 dB".
inline juce::String quantity_text(const ParameterDescriptor& descriptor, double value) {
    const auto unit = juce::String(std::string(descriptor.unit));
    if (unit == "Hz") {
        if (value >= 1000) return juce::String(value / 1000, 2) + " kHz";
        return juce::String(value, value < 100 ? 1 : 0) + " Hz";
    }
    if (unit == "ms" && value >= 100) return value >= 1000 ? juce::String(value / 1000, 2) + " s" : juce::String(juce::roundToInt(value)) + " ms";
    const auto digits = descriptor.kind == ParameterKind::integer ? 0 : descriptor.step < 0.01 ? 2 : 1;
    // JUCE reads zero decimals as "as many as needed".
    const auto number = digits == 0 ? juce::String(juce::roundToInt(value)) : juce::String(value, digits);
    if (unit.isEmpty() || unit.startsWithChar(':')) return number + unit;
    return number + " " + unit;
}

// A frequency as a musician writes it: "2k", or a note name such as "A4" (440 Hz) or "Bb2". Middle C is C4.
inline std::optional<double> frequency_from_text(const juce::String& entry) {
    const auto text = entry.removeCharacters(" ").replaceCharacter(',', '.').toLowerCase();
    if (text.endsWithChar('k') && text.dropLastCharacters(1).containsOnly("0123456789.") && text.length() > 1)
        return text.getDoubleValue() * 1000;
    constexpr std::array steps{9, 11, 0, 2, 4, 5, 7}; // From A to G, above C.
    if (text.isEmpty() || text[0] < 'a' || text[0] > 'g') return {};
    const auto accidental = text[1] == '#' ? 1 : text[1] == 'b' ? -1 : 0;
    const auto octave = text.substring(accidental ? 2 : 1);
    if (octave.isEmpty() || octave.length() > 2 || !octave.containsOnly("-0123456789")) return {};
    const auto note = steps[static_cast<std::size_t>(text[0] - 'a')] + accidental + 12 * (octave.getIntValue() + 1);
    return 440 * std::pow(2., (note - 69) / 12.);
}

inline double quantity_from_text(const ParameterDescriptor& descriptor, const juce::String& entry, double fallback) {
    const auto text = entry.removeCharacters(" ").replaceCharacter(',', '.').toStdString();
    if (descriptor.unit == "Hz")
        if (const auto frequency = frequency_from_text(entry)) return *frequency;
    if (const auto quantity = decode_quantity(text)) {
        try { return std::visit([](auto item) { return static_cast<double>(item); }, resolve_quantity(descriptor, *quantity)); }
        catch (const Error&) { return fallback; }
    }
    return entry.containsAnyOf("0123456789") ? juce::String(text).getDoubleValue() : fallback;
}

// A knob whose drag can be heard before it commits. Escape abandons the drag: nothing commits.
class DeviceKnob final : public juce::Slider {
public:
    enum class Drag { none, active, cancelled };
    DeviceKnob() : juce::Slider(juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow) {}
    bool keyPressed(const juce::KeyPress& key) override {
        if (key != juce::KeyPress::escapeKey || drag != Drag::active) return juce::Slider::keyPressed(key);
        drag = Drag::cancelled;
        if (preview) preview(nullptr);
        return true;
    }
    Drag drag{};
    std::function<void(const ParameterValue*)> preview;
};

// `begin` runs when a drag starts. `write` receives the value and whether it ends a drag; without a drag it
// runs for every wheel, keyboard or text edit. `preview` receives each value of a drag, and null when it is abandoned.
inline DeviceControl make_device_control(const ParameterDescriptor& descriptor, Theme& theme, int text_width,
                                         std::function<void()> begin, std::function<void(ParameterValue, bool)> write,
                                         std::function<void(const ParameterValue*)> preview = {},
                                         ControlLook look = ControlLook::standard) {
    if (descriptor.kind == ParameterKind::choice) {
        auto box = std::make_unique<juce::ComboBox>();
        auto* control = box.get();
        const auto choices = descriptor.choices;
        for (std::size_t i = 0; i < choices.size(); ++i)
            control->addItem(juce::String(std::string(choices[i].label)), static_cast<int>(i + 1));
        control->onChange = [control, choices, write] {
            if (const auto id = control->getSelectedId()) write(choices[static_cast<std::size_t>(id - 1)].value, false);
        };
        return {std::move(box), [control, choices](const ParameterValue& value) {
            const auto chosen = std::ranges::find(choices, std::get<std::int32_t>(value), &ParameterChoice::value);
            control->setSelectedId(chosen == choices.end() ? 0 : static_cast<int>(chosen - choices.begin()) + 1,
                                   juce::dontSendNotification);
        }};
    }
    if (descriptor.kind == ParameterKind::boolean) {
        auto button = std::make_unique<LedToggle>(theme);
        auto* control = button.get();
        control->onClick = [control, write] { write(control->getToggleState(), false); };
        return {std::move(button), [control](const ParameterValue& value) {
            control->setToggleState(std::get<bool>(value), juce::dontSendNotification);
        }};
    }
    auto slider = std::make_unique<DeviceKnob>();
    slider->preview = std::move(preview);
    auto* control = slider.get();
    const bool integral = descriptor.kind == ParameterKind::integer;
    control->setWantsKeyboardFocus(true);
    if (descriptor.scale == ParameterScale::logarithmic || descriptor.scale == ParameterScale::quadratic) {
        // Turning the knob moves along the parameter's scale, not evenly in its unit.
        juce::NormalisableRange<double> range(descriptor.minimum, descriptor.maximum,
            [scale = descriptor.scale](double low, double high, double position) { return scale_value(scale, low, high, position); },
            [scale = descriptor.scale](double low, double high, double value) { return scale_position(scale, low, high, value); },
            [step = descriptor.step](double low, double high, double value) {
                return juce::jlimit(low, high, step > 0 ? std::round(value / step) * step : value);
            });
        range.interval = descriptor.step;
        control->setNormalisableRange(range);
    } else {
        control->setRange(descriptor.minimum, descriptor.maximum, descriptor.step);
    }
    control->setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    // A full turn of the mouse covers the range; Ctrl+drag (or Cmd on macOS) moves finely.
    control->setMouseDragSensitivity(240);
    control->setVelocityBasedMode(false);
    control->setVelocityModeParameters(0.4, 1, 0.02, true, juce::ModifierKeys::ctrlModifier);
    if (descriptor.unit == "note") {
        // MIDI note values read as names, with middle C (60) as C4.
        control->textFromValueFunction = [](double value) {
            const auto note = juce::roundToInt(value);
            return note_name(note) + " (" + juce::String(note) + ")";
        };
        control->valueFromTextFunction = [](const juce::String& entry) {
            const auto trimmed = entry.trim();
            if (trimmed.containsOnly("0123456789")) return trimmed.getDoubleValue();
            for (int note = 0; note < 128; ++note)
                if (trimmed.upToFirstOccurrenceOf(" ", false, false).equalsIgnoreCase(note_name(note))) return double(note);
            return 60.0;
        };
    } else {
        control->textFromValueFunction = [&descriptor](double value) { return quantity_text(descriptor, value); };
        control->valueFromTextFunction = [&descriptor, control](const juce::String& entry) {
            return quantity_from_text(descriptor, entry, control->getValue());
        };
    }
    if (look == ControlLook::fader) {
        control->setSliderStyle(juce::Slider::LinearVertical);
        control->setComponentID(Theme::compact_fader);
    }
    if (look == ControlLook::compact) control->setTextBoxStyle(juce::Slider::TextBoxRight, false, 58, 18);
    else control->setTextBoxStyle(juce::Slider::TextBoxBelow, false, text_width, 18);
    control->setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    control->setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    control->setDoubleClickReturnValue(true, std::visit([](auto value) { return double(value); }, descriptor.initial));
    const auto value = [control, integral]() -> ParameterValue {
        if (integral) return static_cast<std::int32_t>(control->getValue());
        return control->getValue();
    };
    // JUCE reports the last movement of a drag before it ends, so only the end writes.
    using Drag = DeviceKnob::Drag;
    control->onDragStart = [control, begin = std::move(begin)] { control->drag = Drag::active; begin(); };
    control->onValueChange = [control, write, value] {
        if (control->drag == Drag::none) write(value(), false);
        else if (control->drag == Drag::active && control->preview) {
            const auto heard = value();
            control->preview(&heard);
        }
    };
    control->onDragEnd = [control, write, value] {
        const auto drag = std::exchange(control->drag, Drag::none);
        if (drag == Drag::active) write(value(), true);
        else if (drag == Drag::cancelled && control->preview) control->preview(nullptr); // Shows the committed value again.
    };
    control->updateText();
    return {std::move(slider), [control](const ParameterValue& current) {
        if (control->drag != Drag::active) control->setValue(std::visit([](auto item) { return static_cast<double>(item); }, current),
                                          juce::dontSendNotification);
    }};
}

} // namespace kj::ui
