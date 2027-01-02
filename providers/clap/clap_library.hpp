#pragma once

#include <juce_events/juce_events.h>
#include "clap_host.hpp"
#include "../common/library.hpp"
#include <stop_token>

namespace kj::clap {
using ::kj::hosting::SearchedFolder;
juce::Array<juce::File> default_locations();
std::vector<ScanEntry> scan_isolated(const juce::File& module, std::stop_token);
juce::String scan_child(const juce::File& module);
int write_scan_child_response(const juce::File& module) noexcept;
int processor_child(const juce::StringArray& args) noexcept;
struct LibraryTraits;
using Library = ::kj::hosting::PluginLibrary<ScanEntry, LibraryTraits>;

struct LibraryTraits {
    static constexpr const char* format_name = "CLAP";
    static constexpr const char* extension = "clap";
    static constexpr const char* cache_filename = "clap-library-v1.xml";
    static constexpr const char* cache_tag = "kj-clap-library";

    static juce::Array<juce::File> default_locations() { return kj::clap::default_locations(); }
    static juce::File module_binary(const juce::File& module) {
        try { return clap_binary_file(module); }
        catch (const Error&) { return module; }
    }
    static std::vector<ScanEntry> scan_isolated(const juce::File& module, std::stop_token stop) {
        return kj::clap::scan_isolated(module, stop);
    }
    static bool read_entry(const juce::XmlElement& item, const juce::String& path, ScanEntry& entry) {
        if (item.getNumChildElements() || !item.hasTagName("plugin") || item.getNumAttributes() > 8) return false;
        entry.type = item.getStringAttribute("type").toStdString();
        entry.plugin_id = item.getStringAttribute("plugin_id").toStdString();
        entry.name = item.getStringAttribute("name").toStdString();
        entry.publisher = item.getStringAttribute("vendor").toStdString();
        entry.version = item.getStringAttribute("version").toStdString();
        entry.fingerprint = lowercase_hex(item.getStringAttribute("sha256").toStdString());
        entry.instrument = item.getStringAttribute("instrument").getIntValue() != 0;
        entry.path = path.toStdString();
        return valid_device_id(entry.type) && entry.type.starts_with("clap.") &&
            valid_clap_plugin_id(entry.plugin_id) && entry.type == clap_device_type(entry.plugin_id) &&
            valid_name(entry.name) && (entry.publisher.empty() || valid_name(entry.publisher)) &&
            (entry.version.empty() || valid_name(entry.version)) &&
            entry.fingerprint.size() == 64 && juce::String(entry.fingerprint).containsOnly("abcdef0123456789");
    }
    static std::unique_ptr<juce::XmlElement> write_entry(const ScanEntry& entry) {
        auto xml = std::make_unique<juce::XmlElement>("plugin");
        xml->setAttribute("type", juce::String(entry.type));
        xml->setAttribute("plugin_id", juce::String(entry.plugin_id));
        xml->setAttribute("name", juce::String(entry.name));
        if (!entry.publisher.empty()) xml->setAttribute("vendor", juce::String(entry.publisher));
        if (!entry.version.empty()) xml->setAttribute("version", juce::String(entry.version));
        xml->setAttribute("sha256", juce::String(entry.fingerprint));
        xml->setAttribute("instrument", entry.instrument ? 1 : 0);
        return xml;
    }
};

class Host {
public:
    Host(DeviceCatalog&, std::function<void(std::string_view)> changed = {}, bool local_reference = false,
         juce::File storage = ::kj::hosting::plugin_settings_folder(),
         juce::Array<juce::File> installed = default_locations());
    ~Host();
    void start_library(std::function<void(juce::String, bool)> status, std::function<void()> offers_changed);
    void rescan();
    std::vector<SearchedFolder> folders() const;
    void add_folder(const juce::File&);
    void change_folder(const juce::String& path, const juce::File& to);
    void remove_folder(const juce::String& path);
    juce::String progress() const;
    juce::String report() const;
    std::vector<ScanEntry> offers() const;
    void prepare(const std::string& type);
    struct Load { std::function<void()> work, finish; };
    Load begin(const std::string& type);
    bool has_editor(const InstrumentProvider*) const;
    EditorSession open_editor(const DeviceState&, void* main_window,
        std::function<void(DeviceState, std::optional<DeviceParameter>)>,
        std::function<void()>, std::function<void(juce::String)>);
    std::string admit(const ScanEntry&);
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    int finish_library();
#endif
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace kj::clap
