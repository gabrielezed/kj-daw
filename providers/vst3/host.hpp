#pragma once

#include <kj/devices.hpp>
#include <juce_audio_processors/juce_audio_processors.h>

namespace kj::vst3 {

namespace isolation::presentation { struct Bridge; }
struct ScanEntry {
    juce::PluginDescription description;
    std::string type, fingerprint;
};

// A folder searched for plug-ins and what the last search found there.
struct SearchedFolder {
    enum class State { waiting, found, missing, incomplete };
    juce::String path, problem;
    bool standard{}; // An installed location, which the musician cannot remove.
    State state{};
    int plugins{};
};

int processor_child(const juce::StringArray&) noexcept;
juce::String scan_child(const juce::File& bundle);
int write_scan_child_response(const juce::File& bundle) noexcept;
std::vector<ScanEntry> scan_isolated(const juce::File& bundle, std::stop_token);
juce::Array<juce::File> default_locations();

class Host {
public:
    Host(DeviceCatalog&, std::function<void(std::string_view)> changed = {}, bool local_reference = false);
    ~Host();
    // Scans installed locations and added folders in the background, reusing the cache for unchanged modules.
    // Status text goes to `status`; `offers_changed` runs on the message thread when a scan completes.
    void start_library(std::function<void(juce::String, bool)> status, std::function<void()> offers_changed);
    void rescan();
    // The installed locations, then the musician's folders. An edit is saved at once and searches again; it throws
    // when the folder cannot be listed or the list cannot be saved. Nothing on disk is touched by removing a folder.
    std::vector<SearchedFolder> folders() const;
    void add_folder(const juce::File&);
    void change_folder(const juce::String& path, const juce::File& to);
    void remove_folder(const juce::String& path);
    juce::String progress() const; // Empty while no scan runs.
    juce::String report() const;
    // Discovered classes, loaded or not.
    std::vector<ScanEntry> offers() const;
    // Loads a discovered class into the catalog unless it is loaded already. Throws when it cannot load.
    void prepare(const std::string& type);
    // The same load in two parts. `work` starts the plug-in process, may run on any thread and never throws.
    // `finish` publishes the class on the message thread and throws when it cannot load. Both are empty when the
    // class is loaded already.
    struct Load { std::function<void()> work, finish; };
    Load begin(const std::string& type);
    bool has_editor(const InstrumentProvider*) const;
    EditorSession open_editor(const DeviceState&, void* main_window,
        std::function<void(DeviceState, std::optional<DeviceParameter>)>,
        std::function<void()>, std::function<void(juce::String)>);
    std::pair<std::unique_ptr<juce::Component>, EditorSession> make_editor(const DeviceState&, std::function<void(DeviceState, std::optional<DeviceParameter>)>,
                                                  std::function<void()>, std::function<void(juce::String)>,
                                                  isolation::presentation::Bridge* = nullptr);
    std::string admit(const ScanEntry&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace kj::vst3
