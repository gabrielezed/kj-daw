#pragma once

#include "host.hpp"
#include "../common/host_protocol.hpp"
#include "../common/locked_binary.hpp"

namespace kj::vst3 {

using ::kj::hosting::Handle;
using ::kj::hosting::LockedBinary;

inline juce::File binary_file(const juce::File& bundle) {
    if (!bundle.hasFileExtension("vst3"))
        throw Error(ErrorCode::invalid, "Select a VST3 module or bundle");
    return bundle.isDirectory() ? bundle.getChildFile("Contents/x86_64-win")
        .getChildFile(bundle.getFileName()) : bundle;
}

inline std::shared_ptr<const LockedBinary> lock_bundle(const juce::File& bundle) {
    return std::make_shared<LockedBinary>(binary_file(bundle));
}

inline ::kj::hosting::PluginTarget target_of(const ScanEntry& entry) {
    ::kj::hosting::PluginTarget target;
    target.format = ::kj::hosting::PluginFormat::vst3;
    target.type = entry.type;
    target.path = entry.description.fileOrIdentifier.toStdString();
    target.binary = binary_file(juce::File(entry.description.fileOrIdentifier)).getFullPathName().toStdString();
    target.fingerprint = entry.fingerprint;
    target.plugin_id = entry.type.size() > 5 ? entry.type.substr(5) : std::string{};
    target.format_uid = entry.description.uniqueId;
    target.instrument = entry.description.isInstrument;
    target.processor_role = "--vst3-processor-child";
    target.editor_role = "--vst3-editor-child";
    target.probe_role = "--isolation-probe-child";
    return target;
}

std::unique_ptr<juce::AudioPluginInstance> create(const juce::PluginDescription&, ProcessorSetup);
juce::MemoryBlock preset(juce::AudioPluginInstance&);
std::string identity(const juce::MemoryBlock&);

} // namespace kj::vst3
