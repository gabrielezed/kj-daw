#pragma once

#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"

namespace kj::ui {

class InstrumentEditor final : public juce::Component {
public:
    InstrumentEditor(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Track instrument");
        addAndMakeVisible(type);
        addAndMakeVisible(wave);
        addAndMakeVisible(reset);
        addAndMakeVisible(preview);
        type.setTitle("Instrument type");
        type.addItem("Reference Sine", 1);
        type.addItem("Poly Synth", 2);
        wave.setTitle("Oscillator waveform");
        wave.addItem("Sine", 1);
        wave.addItem("Triangle", 2);
        wave.addItem("Saw", 3);
        wave.addItem("Square", 4);
        type.onChange = [this] {
            if (const auto id = type.getSelectedId()) apply(SetTrackInstrument{track, static_cast<InstrumentType>(id - 1)});
        };
        wave.onChange = [this] {
            if (const auto id = wave.getSelectedId()) apply(SetSynthParameter{track, SynthParameter::waveform, id - 1});
        };
        reset.onClick = [this] {
            std::vector<Command> commands;
            for (const auto& parameter : synth_parameters)
                commands.emplace_back(SetSynthParameter{track, parameter.id, parameter.initial});
            commit(commands, state.view.revision);
        };
        preview.onClick = [this] { if (audition) audition(track); };
        for (std::size_t i = 0; i < knobs.size(); ++i) {
            auto& field = knobs[i];
            const auto& parameter = synth_parameters[i + 1];
            const juce::String name(parameter.name.data());
            field.label.setText(name.substring(0, 1).toUpperCase() + name.substring(1), juce::dontSendNotification);
            field.control.setTitle(field.label.getText());
            field.control.setWantsKeyboardFocus(true);
            field.control.setRange(parameter.minimum, parameter.maximum, 1);
            field.control.setTextValueSuffix(" " + juce::String(parameter.unit.data()));
            field.control.setTextBoxStyle(juce::Slider::TextBoxRight, false, 104, 24);
            field.control.setDoubleClickReturnValue(true, parameter.initial);
            field.control.onDragStart = [this, &field] {
                field.gesture = state.view.revision;
                field.target = track;
            };
            const auto write = [this, &field, id = parameter.id](TrackId target, Revision base) {
                const std::array<Command, 1> commands{SetSynthParameter{target, id, int(field.control.getValue())}};
                commit(commands, base);
            };
            field.control.onValueChange = [this, &field, write] {
                if (!field.gesture) write(track, state.view.revision);
            };
            field.control.onDragEnd = [&field, write] {
                if (!field.gesture) return;
                const auto base = *field.gesture;
                field.gesture.reset();
                write(field.target, base);
            };
            addAndMakeVisible(field.label);
            addAndMakeVisible(field.control);
        }
    }

    void show(TrackId id) {
        track = id;
        refresh();
    }

    void refresh() {
        const auto& tracks = state.view.project->tracks;
        const auto found = std::ranges::find(tracks, track, &Track::id);
        const bool available = found != tracks.end();
        const bool synth = available && found->instrument.type == InstrumentType::poly_synth;
        title = available ? juce::String(found->name) : "Track unavailable";
        type.setEnabled(available);
        type.setSelectedId(available ? int(found->instrument.type) + 1 : 0, juce::dontSendNotification);
        preview.setEnabled(available);
        wave.setVisible(synth);
        reset.setVisible(synth);
        if (synth) wave.setSelectedId(int(found->instrument.synth.waveform) + 1, juce::dontSendNotification);
        for (std::size_t i = 0; i < knobs.size(); ++i) {
            auto& field = knobs[i];
            field.label.setVisible(synth);
            field.control.setVisible(synth);
            if (synth && !field.gesture)
                field.control.setValue(found->instrument.synth.get(synth_parameters[i + 1].id), juce::dontSendNotification);
        }
        resized();
        repaint();
    }

    void resized() override {
        auto bounds = getLocalBounds().reduced(12);
        bounds.removeFromTop(30);
        type.setBounds(bounds.removeFromTop(28));
        bounds.removeFromTop(6);
        wave.setBounds(bounds.removeFromTop(28));
        for (auto& field : knobs) {
            auto row = bounds.removeFromTop(32);
            field.label.setBounds(row.removeFromLeft(60));
            field.control.setBounds(row);
        }
        auto footer = getLocalBounds().reduced(12).removeFromBottom(28);
        preview.setBounds(footer.removeFromRight(92));
        reset.setBounds(footer.removeFromLeft(112));
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, title, {12, 0, getWidth() - 24, 38}, theme.colors.ink, 14, true);
    }

    std::function<void(TrackId)> audition;
    std::function<void(const juce::String&)> report;

private:
    struct Field {
        juce::Label label;
        juce::Slider control{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
        std::optional<Revision> gesture;
        TrackId target{};
    };
    WorkspaceState& state;
    Theme& theme;
    TrackId track{};
    juce::String title;
    juce::ComboBox type, wave;
    juce::TextButton reset{"Reset Defaults"}, preview{"Audition"};
    std::array<Field, 5> knobs;

    void apply(Command command) {
        const std::array commands{std::move(command)};
        commit(commands, state.view.revision);
    }

    void commit(std::span<const Command> commands, Revision base) {
        try { state.commit(commands, base); }
        catch (const std::exception& e) { if (report) report(e.what()); }
        refresh();
    }
};

} // namespace kj::ui
