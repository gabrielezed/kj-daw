#pragma once

#include "DeviceControl.hpp"

namespace kj::ui {

// The track whose notes play an effect (ADR-087).
class NotesPanel final : public juce::Component {
public:
    struct Source { TrackId id; juce::String name; };
    static constexpr int height = 74;

    explicit NotesPanel(std::function<void(TrackId)> commit) : write(std::move(commit)) {
        source.setTitle("Notes source");
        source.setTooltip("Track whose notes play this effect. It can be muted, and needs no instrument.");
        source.onChange = [this] {
            const auto index = static_cast<std::size_t>(source.getSelectedItemIndex());
            if (index <= sources.size()) write(index ? sources[index - 1].id : TrackId{});
        };
        addAndMakeVisible(source);
    }

    // `own` names what the effect plays without a source: its own track, or nothing on a group and the master.
    void show(const juce::String& own, std::vector<Source> available, TrackId value) {
        sources = std::move(available);
        source.clear(juce::dontSendNotification);
        source.addItem(own, 1);
        for (std::size_t i = 0; i < sources.size(); ++i) source.addItem(sources[i].name, static_cast<int>(i) + 2);
        const auto chosen = std::ranges::find(sources, value, &Source::id);
        source.setSelectedItemIndex(chosen == sources.end() ? 0 : static_cast<int>(chosen - sources.begin()) + 1, juce::dontSendNotification);
    }

    void resized() override { source.setBounds(getLocalBounds().withTrimmedTop(ControlPanels::header).reduced(12, 11)); }

private:
    std::function<void(TrackId)> write;
    std::vector<Source> sources;
    juce::ComboBox source;
};

} // namespace kj::ui
