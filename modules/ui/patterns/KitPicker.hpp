#pragma once

#include "../components/LampButton.hpp"
#include "../components/SoundChoice.hpp"

#include <functional>
#include <memory>

namespace kj::ui {

// Chooses the sounds of one group that become tracks. It only collects the choice; the caller makes the edit.
class KitPicker final : public juce::Component {
public:
    KitPicker(Theme& appearance, const ParameterDescriptor& sounds, std::string_view group) : theme(appearance), name(std::string(group)) {
        setTitle("Kit " + name);
        for (const auto& choice : sounds.choices) {
            if (choice.group != group) continue;
            auto& row = *rows.emplace_back(std::make_unique<Row>(theme, choice));
            row.wanted.setClickingTogglesState(true);
            row.wanted.setToggleState(true, juce::dontSendNotification);
            row.wanted.onClick = [this] { count(); };
            row.hear.setButtonText("Hear");
            row.hear.setTitle("Hear " + row.wanted.getName());
            row.hear.onClick = [this, value = choice.value] { if (hear) hear(value); };
            addAndMakeVisible(row.wanted);
            addAndMakeVisible(row.hear);
        }
        add.onClick = [this] {
            std::vector<ParameterChoice> chosen;
            for (const auto& row : rows) if (row->wanted.getToggleState()) chosen.push_back(row->choice);
            if (accept) accept(chosen);
        };
        addAndMakeVisible(add);
        count();
        setSize(300, 40 + static_cast<int>(rows.size()) * 30 + 44);
    }
    void resized() override {
        auto area = getLocalBounds().reduced(12, 0).withTrimmedTop(36);
        for (auto& row : rows) {
            auto line = area.removeFromTop(30).reduced(0, 3);
            row->hear.setBounds(line.removeFromRight(58));
            row->wanted.setBounds(line.withTrimmedRight(6));
        }
        add.setBounds(area.withTrimmedTop(8).removeFromTop(28));
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        text(g, name, {12, 0, getWidth() - 24, 36}, theme.colors.ink, 14, true);
    }

    std::function<void(std::int32_t)> hear;
    std::function<void(const std::vector<ParameterChoice>&)> accept;

private:
    struct Row {
        Row(Theme& appearance, const ParameterChoice& sound)
            : choice(sound), wanted(appearance, juce::String(std::string(sound.label)), "Adds this sound as a track") {}
        ParameterChoice choice;
        LampButton wanted;
        juce::TextButton hear;
    };
    Theme& theme;
    juce::String name;
    std::vector<std::unique_ptr<Row>> rows;
    juce::TextButton add;

    void count() {
        const auto wanted = std::ranges::count_if(rows, [](const auto& row) { return row->wanted.getToggleState(); });
        add.setButtonText(wanted == 1 ? "Add 1 Track" : "Add " + juce::String(static_cast<int>(wanted)) + " Tracks");
        add.setEnabled(wanted > 0);
    }
};

} // namespace kj::ui
