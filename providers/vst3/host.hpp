#pragma once

#include <kj/devices.hpp>
#include <juce_audio_processors/juce_audio_processors.h>

namespace kj::vst3 {

struct ScanEntry {
    juce::PluginDescription description;
    std::string type, fingerprint;
};

juce::String scan_child(const juce::File& bundle);
int write_scan_child_response(const juce::File& bundle) noexcept;
std::vector<ScanEntry> scan_isolated(const juce::File& bundle, std::stop_token);
juce::Array<juce::File> default_locations();

class Host {
public:
    Host(DeviceCatalog&, std::function<void(std::string_view)> changed = {});
    ~Host();
    void show_scan();
    bool has_editor(const InstrumentProvider*) const;
    std::pair<std::unique_ptr<juce::Component>, EditorSession> make_editor(const DeviceState&, std::function<void(DeviceState, std::optional<DeviceParameter>)>,
                                                  std::function<void()>, std::function<void(juce::String)>);
    std::string admit(const ScanEntry&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace kj::vst3
