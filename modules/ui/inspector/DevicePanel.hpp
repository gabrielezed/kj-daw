#pragma once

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
    // For effects (ADR-067). The picker of the key channel, or null. It belongs to the editor.
    juce::Component* key{};
    // Sets a declared listening control of the running effect, and returns those that differ from their defaults.
    std::function<void(std::string_view control, const ParameterValue&)> listen{};
    std::function<std::vector<DeviceParameter>()> listening{};
};

// The dedicated editor of a device type. It reads the public state and changes it only through its host, so everything
// it does is also possible through the public API.
class DevicePanel : public juce::Component {
public:
    // The committed state, after each change of the project.
    virtual void show(const DeviceState& state) = 0;
    // A value that is heard but not committed, while its control moves. `show` follows when the movement ends.
    virtual void hear(std::string_view parameter, const ParameterValue& value) = 0;
    // What a running effect measured since the last call, oldest first, one entry every 10 ms in the order of its reading
    // descriptors. Called while the panel is open and new entries exist.
    virtual void measured(std::span<const ReadingFeed::Values>) {}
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

private:
    std::map<std::string, Factory, std::less<>> panels;
};

} // namespace kj::ui
