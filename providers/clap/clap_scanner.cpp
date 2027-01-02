#include "clap_host.hpp"
#include "../common/locked_binary.hpp"
#include "../common/scanner_process.hpp"
#include <stop_token>

namespace kj::clap {
namespace {
constexpr std::size_t max_output = 128 * 1024;
constexpr std::size_t max_entries = 64;

bool has_feature(const clap_plugin_descriptor_t& descriptor, bool& instrument, bool& effect) {
    if (!descriptor.features) return true;
    for (std::size_t i = 0; i < 64; ++i) {
        const auto* feature = descriptor.features[i];
        if (!feature) return true;
        if (std::strcmp(feature, CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0) instrument = true;
        else if (std::strcmp(feature, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) == 0) effect = true;
    }
    throw Error(ErrorCode::invalid, "CLAP descriptor has too many features");
}

void add_location(juce::Array<juce::File>& result, const juce::String& path) {
    if (path.isEmpty()) return;
    const juce::File file(path);
    if (!result.contains(file)) result.add(file);
}
} // namespace

juce::String scan_child(const juce::File& module) {
    const auto binary = ::kj::hosting::LockedBinary(clap_binary_file(module));
    const auto path = module.getFullPathName();
    ClapModule loaded(path.toStdString());
    const auto* factory = loaded.factory();
    const auto count = factory->get_plugin_count(factory);
    if (count > max_module_classes) throw Error(ErrorCode::limit, "Too many classes in CLAP module");
    juce::XmlElement response("clap-scan");
    response.setAttribute("sha256", juce::String(binary.digest));
    HostContext context;
    std::vector<std::string> types;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* descriptor = factory->get_plugin_descriptor(factory, i);
        if (!descriptor) throw Error(ErrorCode::invalid, "CLAP factory returned an invalid descriptor");
        if (!descriptor->clap_version.major || !clap_version_is_compatible(descriptor->clap_version) ||
            !descriptor->id || !descriptor->name)
            throw Error(ErrorCode::invalid, "CLAP descriptor is missing its version, id or name");
        const std::string_view id(descriptor->id);
        if (!valid_clap_plugin_id(id)) throw Error(ErrorCode::invalid, "CLAP plug-in id is empty or too long");
        bool instrument = false, effect = false;
        has_feature(*descriptor, instrument, effect);
        if (!instrument && !effect) continue;
        if (instrument && effect)
            throw Error(ErrorCode::invalid, "CLAP class claims both instrument and audio-effect features");
        const auto type = clap_device_type(id);
        if (!valid_device_id(type)) throw Error(ErrorCode::invalid, "CLAP class has an unusable identity");
        if (std::ranges::find(types, type) != types.end())
            throw Error(ErrorCode::invalid, "Duplicate CLAP plug-in id in module");
        types.push_back(type);
        context.reset_requests();
        ClapPlugin plugin;
        plugin.create(*factory, context, descriptor->id);
        validate_plugin_surface(plugin, instrument);
        auto* row = response.createNewChildElement("plugin");
        row->setAttribute("type", juce::String(type));
        row->setAttribute("plugin_id", juce::String(id.data(), id.size()));
        row->setAttribute("name", juce::String(clean_metadata_name(descriptor->name, descriptor->id)));
        row->setAttribute("vendor", juce::String(sanitize_metadata_name(descriptor->vendor ? descriptor->vendor : "")));
        row->setAttribute("version", juce::String(sanitize_metadata_name(descriptor->version ? descriptor->version : "")));
        row->setAttribute("instrument", instrument ? 1 : 0);
        plugin.reset();
    }
    return response.toString(juce::XmlElement::TextFormat().singleLine().withoutHeader());
}

int write_scan_child_response(const juce::File& module) noexcept {
    try {
        juce::String response;
        try { response = scan_child(module); }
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

std::vector<ScanEntry> scan_isolated(const juce::File& module, std::stop_token stop) {
    const auto data = ::kj::hosting::run_scanner_child(module, L"--scan-clap-child", max_output, stop);
    if (data.contains("<!") || data.contains("<?") ||
        std::count(data.toRawUTF8(), data.toRawUTF8() + data.getNumBytesAsUTF8(), '<') > max_entries * 2 + 2)
        throw Error(ErrorCode::format, "Malformed CLAP scanner metadata");
    const auto xml = juce::parseXML(data);
    if (xml && xml->hasTagName("scan-error") && !xml->getNumChildElements())
        throw Error(ErrorCode::invalid, xml->getStringAttribute("message").substring(0, 256).toStdString());
    if (!xml || !xml->hasTagName("clap-scan") || xml->getNumChildElements() > max_entries)
        throw Error(ErrorCode::format, "Invalid CLAP scanner response");
    const auto digest = lowercase_hex(xml->getStringAttribute("sha256").toStdString());
    if (digest.size() != 64 || !juce::String(digest).containsOnly("abcdef0123456789"))
        throw Error(ErrorCode::format, "Invalid CLAP fingerprint in scanner metadata");
    std::vector<ScanEntry> result;
    for (const auto* child : xml->getChildIterator()) {
        if (child->getNumChildElements() || child->getNumAttributes() > 10 || !child->hasTagName("plugin"))
            throw Error(ErrorCode::format, "Invalid CLAP plug-in entry in scanner metadata");
        ScanEntry entry;
        entry.type = child->getStringAttribute("type").toStdString();
        entry.plugin_id = child->getStringAttribute("plugin_id").toStdString();
        entry.name = child->getStringAttribute("name").toStdString();
        entry.publisher = child->getStringAttribute("vendor").toStdString();
        entry.version = child->getStringAttribute("version").toStdString();
        entry.fingerprint = digest;
        entry.path = module.getFullPathName().toStdString();
        entry.instrument = child->getStringAttribute("instrument").getIntValue() != 0;
        if (!valid_device_id(entry.type) || !entry.type.starts_with("clap.") ||
            !valid_clap_plugin_id(entry.plugin_id) || entry.type != clap_device_type(entry.plugin_id) ||
            !valid_name(entry.name) || (!entry.publisher.empty() && !valid_name(entry.publisher)) ||
            (!entry.version.empty() && !valid_name(entry.version)) ||
            std::ranges::any_of(result, [&](const auto& other) { return entry.type == other.type; }))
            throw Error(ErrorCode::format, "Invalid or duplicate CLAP plug-in class in scanner metadata");
        result.push_back(std::move(entry));
    }
    return result;
}

juce::Array<juce::File> default_locations() {
    juce::Array<juce::File> result;
    const auto common = juce::SystemStats::getEnvironmentVariable("CommonProgramFiles", {});
    if (common.isNotEmpty()) add_location(result, common + "\\CLAP");
    const auto local = juce::SystemStats::getEnvironmentVariable("LOCALAPPDATA", {});
    if (local.isNotEmpty()) add_location(result, local + "\\Programs\\Common\\CLAP");
    const auto clap_path = juce::SystemStats::getEnvironmentVariable("CLAP_PATH", {});
    if (clap_path.isNotEmpty()) {
        auto tokens = juce::StringArray::fromTokens(clap_path, ";", "\"");
        for (auto token : tokens) {
            token = token.trim().unquoted();
            if (token.isNotEmpty()) add_location(result, juce::File(token).getFullPathName());
        }
    }
    return result;
}
} // namespace kj::clap
