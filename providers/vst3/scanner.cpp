#include "internal.hpp"

#include <chrono>
#include <thread>

namespace kj::vst3 {
namespace {
constexpr std::size_t max_output = 128 * 1024;
constexpr int max_entries = 32;

std::wstring quote(const std::wstring& argument) {
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (const auto c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'\"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(2 * slashes, L'\\');
    return result + L"\"";
}

struct ProcessAttributes {
    explicit ProcessAttributes(HANDLE output) {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        storage.resize(bytes);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes))
            throw Error(ErrorCode::io, "Could not initialize scanner process attributes");
        inherited = output;
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited,
                                       sizeof inherited, nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list);
            throw Error(ErrorCode::io, "Could not restrict scanner handle inheritance");
        }
    }
    ~ProcessAttributes() { DeleteProcThreadAttributeList(list); }
    std::vector<std::byte> storage;
    HANDLE inherited{};
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
};

juce::String run(const juce::File& bundle, std::stop_token stop) {
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = 768 * 1024 * 1024;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits))
        throw Error(ErrorCode::io, "Could not constrain the scanner process");
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read{}, write{};
    if (!CreatePipe(&read, &write, &security, 4096))
        throw Error(ErrorCode::io, "Could not open scanner output pipe");
    const Handle input(read), output(write);
    ProcessAttributes attributes(output.value);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = output.value;
    startup.StartupInfo.hStdError = output.value;
    startup.lpAttributeList = attributes.list;
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    auto command = quote(exe.toWideCharPointer()) + L" --scan-vst3-child " + quote(bundle.getFullPathName().toWideCharPointer());
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.toWideCharPointer(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                        &startup.StartupInfo, &process))
        throw Error(ErrorCode::io, "Could not start the scanner");
    const Handle child(process.hProcess), thread(process.hThread);
    if (!AssignProcessToJobObject(job.value, child.value) || ResumeThread(thread.value) == DWORD(-1)) {
        TerminateProcess(child.value, 1);
        throw Error(ErrorCode::io, "Could not start the constrained scanner");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    std::string data;
    std::array<char, 4096> chunk{};
    for (;;) {
        if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Scan cancelled");
        if (std::chrono::steady_clock::now() > deadline) throw Error(ErrorCode::limit, "Scanner timed out after 12 seconds");
        DWORD available{};
        if (!PeekNamedPipe(input.value, nullptr, 0, nullptr, &available, nullptr))
            throw Error(ErrorCode::io, "Scanner output pipe failed");
        if (available) {
            DWORD read_count{};
            if (!ReadFile(input.value, chunk.data(), std::min(available, static_cast<DWORD>(chunk.size())), &read_count, nullptr))
                throw Error(ErrorCode::io, "Could not read scanner output");
            if (data.size() + read_count > max_output) throw Error(ErrorCode::limit, "Scanner output limit exceeded");
            data.append(chunk.data(), read_count);
        } else if (WaitForSingleObject(child.value, 10) == WAIT_OBJECT_0) {
            if (PeekNamedPipe(input.value, nullptr, 0, nullptr, &available, nullptr) && available) continue;
            DWORD code{};
            if (!GetExitCodeProcess(child.value, &code) || code != 0)
                throw Error(ErrorCode::invalid, "Scanner crashed or rejected the module");
            break;
        }
    }
    return juce::String::fromUTF8(data.data(), static_cast<int>(data.size()));
}
}

juce::String scan_child(const juce::File& bundle) {
    const LockedBinary binary(bundle);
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
            diagnostic.setAttribute("message", juce::String(error.what()).substring(0, 256));
            response = diagnostic.toString(juce::XmlElement::TextFormat().singleLine().withoutHeader());
        }
        const auto size = response.getNumBytesAsUTF8();
        DWORD written{};
        return size <= max_output && WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), response.toRawUTF8(),
            static_cast<DWORD>(size), &written, nullptr) && written == size ? 0 : 1;
    } catch (...) { return 1; }
}

std::vector<ScanEntry> scan_isolated(const juce::File& bundle, std::stop_token stop) {
    const auto data = run(bundle, stop);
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
