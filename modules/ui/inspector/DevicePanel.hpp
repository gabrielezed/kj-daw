#pragma once

#include "AudioPicker.hpp"
#include "DeviceControl.hpp"

#include <map>

namespace kj::ui {

// What a dedicated panel gets from the editor that shows it (ADR-068). Controls are bound to their parameter: the editor
// writes them, plays them while they move, and updates them. A panel only places them and draws around them.
struct DevicePanelHost {
    Theme& theme;
    const InstrumentProvider& provider;
    // The control of a parameter. It belongs to the editor, which outlives the panel's use of it. Ask once for each.
    std::function<juce::Component&(std::string_view parameter, ControlLook)> control;
    // Runs operations of the device in one commit and undo step.
    std::function<void(std::vector<DeviceInvocation>)> invoke;
    // For gestures that move several parameters, such as a point on a curve (ADR-072). `preview` plays values that are not
    // committed, and an empty list takes them back. `write` commits all values in one undo step.
    using Changes = std::vector<std::pair<std::string, ParameterValue>>;
    std::function<void(const Changes&)> preview{};
    std::function<void(Changes)> write{};
    // For effects (ADR-067). The picker of the key channel, or null. It belongs to the editor.
    juce::Component* key{};
    // The picker of the track whose notes play the effect, or null (ADR-089). It belongs to the editor.
    juce::Component* notes{};
    // Sets a declared listening control of the running effect, and returns those that differ from their defaults.
    std::function<void(std::string_view control, const ParameterValue&)> listen{};
    std::function<std::vector<DeviceParameter>()> listening{};
    // The other tracks and groups, and the choice of one whose sound `heard` receives after its fader. Zero ends it.
    struct Channel { std::uint64_t id; juce::String name; };
    std::function<std::vector<Channel>()> channels{};
    std::function<void(std::uint64_t channel)> watch{};
    // For effects (ADR-096). The picker of an audio binding, which also loads a dropped file. It belongs to the editor.
    std::function<AudioPicker&(std::string_view binding)> audio{};
    // For instruments. The picker and the waveform with markers of an audio binding. Both belong to the editor.
    struct Source { juce::Component& picker; juce::Component& waveform; };
    std::function<Source(std::string_view binding)> source{};
    std::function<void(unsigned velocity)> play{}; // Plays one note with the committed sound.
};

// The dedicated editor of a device type. It reads the public state and changes it only through its host, so everything
// it does is also possible through the public API.
class DevicePanel : public juce::Component {
public:
    // The committed state, after each change of the project.
    virtual void show(const DeviceState& state) = 0;
    // A value that is heard but not committed, while its control moves. `show` follows when the movement ends.
    virtual void hear(std::string_view parameter, const ParameterValue& value) = 0;
    // The bound audio of an effect that is available, after `show` and when a missing file is restored.
    virtual void show_audio(std::vector<ResolvedAudioAsset>) {}
    // What a running effect measured since the last call, oldest first, one entry every 10 ms in the order of its reading
    // descriptors. Called while the panel is open and new entries exist.
    virtual void measured(std::span<const ReadingFeed::Values>) {}
    // New frames of a signal of the running effect, in the order of its signal descriptors (ADR-072). The channel that the panel
    // watches comes after them.
    virtual void heard(std::size_t signal, std::span<const float> left, std::span<const float> right, unsigned rate) {
        juce::ignoreUnused(signal, left, right, rate);
    }
};

// Dedicated panels by device type. The desktop composition root fills it. A type without one keeps the generic editor.
class DevicePanels {
public:
    using Factory = std::function<std::unique_ptr<DevicePanel>(DevicePanelHost)>;
    void add(std::string type, Factory factory) { panels.insert_or_assign(std::move(type), std::move(factory)); }
    // Null for a type without a panel. The panel already has its size.
    std::unique_ptr<DevicePanel> make(DevicePanelHost host) const {
        const auto found = panels.find(host.provider.id);
        return found == panels.end() ? nullptr : found->second(std::move(host));
    }

    bool has(std::string_view type) const { return panels.contains(type); }

private:
    std::map<std::string, Factory, std::less<>> panels;
};

} // namespace kj::ui
