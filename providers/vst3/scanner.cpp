#include "internal.hpp"
#include "../common/scanner_process.hpp"

namespace kj::vst3 {
namespace {
constexpr std::size_t max_output = 128 * 1024;
constexpr int max_entries = 32;
}

juce::String scan_child(const juce::File& bundle) {
    const LockedBinary binary(binary_file(bundle));
    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> descriptions;
    format.findAllTypesForFile(descriptions, bundle.getFullPathName());
    if (descriptions.size() > max_entries) throw Error(ErrorCode::limit, "Too many classes in VST3 module");
    juce::XmlElement response("instruments");
    response.setAttribute("sha256", juce::String(binary.digest));
    for (const auto* description : descriptions) {
        std::unique_ptr<juce::AudioPluginInstance> plugin;
        // Instruments must instantiate. Effect classes without a stereo insert layout are skipped.
        if (description->isInstrument) plugin = create(*description, {48'000, 256, 2, false});
        else {
            try { plugin = create(*description, {48'000, 256, 2, false}); }
            catch (const Error&) { continue; }
        }
        auto xml = description->createXml();
        xml->setAttribute("type", juce::String(identity(preset(*plugin))));
        response.addChildElement(xml.release());
    }
    return response.toString(juce::XmlElement::TextFormat().singleLine().withoutHeader());
}

int write_scan_child_response(const juce::File& bundle) noexcept {
    try {
        juce::String response;
        try { response = scan_child(bundle); }
        catch (const std::exception& error) {
            juce::XmlElement diagnostic("scan-error");
            diagnostic.setAttribute("message", juce::String::fromUTF8(error.what()).substring(0, 256));
            response = diagnostic.toString(juce::XmlElement::TextFormat().singleLine().withoutHeader());
        }
        const auto size = response.getNumBytesAsUTF8();
        DWORD written{};
        return size <= max_output && WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), response.toRawUTF8(),
            static_cast<DWORD>(size), &written, nullptr) && written == size ? 0 : 1;
    } catch (...) { return 1; }
}

std::vector<ScanEntry> scan_isolated(const juce::File& bundle, std::stop_token stop) {
    const auto data = ::kj::hosting::run_scanner_child(bundle, L"--scan-vst3-child", max_output, stop);
    // The child protocol consists of a shallow, attribute-only XML document.
    if (data.contains("<!") || data.contains("<?") ||
        std::count(data.toRawUTF8(), data.toRawUTF8() + data.getNumBytesAsUTF8(), '<') > max_entries + 2)
        throw Error(ErrorCode::format, "Malformed VST3 scanner metadata");
    const auto xml = juce::parseXML(data);
    if (xml && xml->hasTagName("scan-error") && !xml->getNumChildElements())
        throw Error(ErrorCode::invalid, xml->getStringAttribute("message").substring(0, 256).toStdString());
    if (!xml || !xml->hasTagName("instruments") || xml->getNumChildElements() > max_entries)
        throw Error(ErrorCode::format, "Invalid VST3 scanner response");
    const auto digest = xml->getStringAttribute("sha256");
    if (digest.length() != 64 || !digest.containsOnly("abcdef0123456789"))
        throw Error(ErrorCode::format, "Invalid VST3 fingerprint in scanner metadata");
    std::vector<ScanEntry> result;
    for (const auto* child : xml->getChildIterator()) {
        ScanEntry entry;
        entry.type = child->getStringAttribute("type").toStdString();
        entry.fingerprint = digest.toStdString();
        if (child->getNumChildElements() || child->getNumAttributes() > 24 ||
            !child->hasTagName("PLUGIN") || !entry.description.loadFromXml(*child) ||
            entry.description.pluginFormatName != "VST3" ||
            !valid_name(entry.description.name.toStdString()) || entry.type.size() != 37 ||
            !entry.type.starts_with("vst3.") || !juce::String(entry.type.substr(5)).containsOnly("abcdef0123456789") ||
            std::ranges::any_of(result, [&](const auto& other) { return entry.type == other.type; }))
            throw Error(ErrorCode::format, "Invalid or duplicate plug-in class in scanner metadata");
        entry.description.fileOrIdentifier = bundle.getFullPathName();
        result.push_back(std::move(entry));
    }
    return result;
}

juce::Array<juce::File> default_locations() {
    juce::VST3PluginFormat format;
    const auto search = format.getDefaultLocationsToSearch();
    juce::Array<juce::File> result;
    for (int i = 0; i < search.getNumPaths(); ++i) result.add(search[i]);
    return result;
}

} // namespace kj::vst3
