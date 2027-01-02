#pragma once

#include "internal.hpp"
#include "../common/library.hpp"

namespace kj::vst3 {
struct LibraryTraits {
    static constexpr const char* format_name = "VST3";
    static constexpr const char* extension = "vst3";
    static constexpr const char* cache_filename = "vst3-library-v2.xml";
    static constexpr const char* cache_tag = "kj-vst3-library";

    static juce::Array<juce::File> default_locations() { return kj::vst3::default_locations(); }

    static juce::File module_binary(const juce::File& bundle) {
        try { return binary_file(bundle); }
        catch (const Error&) { return bundle; }
    }

    static std::vector<ScanEntry> scan_isolated(const juce::File& bundle, std::stop_token stop) {
        return kj::vst3::scan_isolated(bundle, stop);
    }

    static bool read_entry(const juce::XmlElement& item, const juce::String& path, ScanEntry& entry) {
        entry.type = item.getStringAttribute("type").toStdString();
        entry.fingerprint = item.getStringAttribute("sha256").toStdString();
        if (item.getNumChildElements() || !item.hasTagName("PLUGIN") ||
            !entry.description.loadFromXml(item) || entry.description.pluginFormatName != "VST3" ||
            !entry.type.starts_with("vst3.") || entry.type.size() != 37 || !valid_device_id(entry.type) ||
            !valid_name(entry.description.name.toStdString()) || entry.fingerprint.size() != 64 ||
            !juce::String(entry.fingerprint).containsOnly("abcdef0123456789"))
            return false;
        entry.description.fileOrIdentifier = path;
        return true;
    }

    static std::unique_ptr<juce::XmlElement> write_entry(const ScanEntry& entry) {
        auto xml = entry.description.createXml();
        xml->setAttribute("type", juce::String(entry.type));
        xml->setAttribute("sha256", juce::String(entry.fingerprint));
        return xml;
    }
};

using Library = ::kj::hosting::PluginLibrary<ScanEntry, LibraryTraits>;
} // namespace kj::vst3
