#pragma once

#include "internal.hpp"
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace kj::vst3 {
namespace {
constexpr juce::int64 cache_limit = 4 * 1024 * 1024;
constexpr std::size_t max_scan_modules = 1024;
constexpr std::size_t max_cached_entries = 4096;
constexpr int max_cache_elements = 8192;
constexpr unsigned max_visited_paths = 65536;

// One VST3 module as last scanned: its classes, or why the scanner rejected it.
struct Module {
    juce::String path, error;
    juce::int64 size{}, modified{};
    std::vector<ScanEntry> entries;
};
using Modules = std::map<juce::String, Module>;

struct Outcome {
    Modules modules;
    juce::String error;
    bool cancelled{};
    int rescanned{};
};

juce::File module_binary(const juce::File& bundle) {
    try { return binary_file(bundle); }
    catch (const Error&) { return bundle; }
}

std::vector<juce::File> find_modules(const juce::Array<juce::File>& roots, const std::function<void()>& check) {
    std::vector<juce::File> modules;
    unsigned visited = 0;
    const auto walk = [&](const auto& self, const juce::File& path, unsigned depth) -> void {
        check();
        if (++visited > max_visited_paths || depth > 16)
            throw Error(ErrorCode::limit, "A plug-in folder is too deep or too large to search");
        const auto flags = GetFileAttributesW(path.getFullPathName().toWideCharPointer());
        if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return;
        if (path.hasFileExtension("vst3")) {
            if (std::ranges::find(modules, path) == modules.end()) modules.push_back(path);
            if (modules.size() > max_scan_modules) throw Error(ErrorCode::limit, "More than 1024 VST3 modules found");
        } else if (flags & FILE_ATTRIBUTE_DIRECTORY) {
            for (const auto& child : juce::RangedDirectoryIterator(path, false, "*", juce::File::findFilesAndDirectories,
                                                                   juce::File::FollowSymlinks::no))
                self(self, child.getFile(), depth + 1);
        }
    };
    for (const auto& root : roots) walk(walk, root, 0);
    return modules;
}

// Scans in the background and keeps a cache keyed by module path, size and modification time, so only new or
// changed modules start the constrained scanner process. Nothing is loaded into KJ here: the host loads a
// discovered plug-in when it is first chosen or when an open project needs it.
class Library final : private juce::Timer {
public:
    Library(std::function<void(juce::String, bool)> on_status, std::function<void()> on_changed,
            juce::File cache = cache_file())
        : status(std::move(on_status)), changed(std::move(on_changed)), cache_path(std::move(cache)) {
        load_cache();
        startTimerHz(4);
    }

    ~Library() override {
        stopTimer();
        worker.request_stop();
        if (worker.joinable()) worker.join();
    }

    void refresh(bool full) {
        if (running) {
            notify("A plug-in scan is already running", false);
            return;
        }
        if (worker.joinable()) worker.join();
        auto roots = default_locations();
        for (const auto& folder : folders) roots.addIfNotAlreadyThere(juce::File(folder));
        running = true;
        {
            std::scoped_lock lock(mutex);
            progress = "Looking for plug-ins...";
            outcome.reset();
        }
        worker = std::jthread([this, roots, known = modules, full](std::stop_token stop) {
            auto result = scan(roots, known, full, stop, &progress, &mutex);
            std::scoped_lock lock(mutex);
            outcome = std::move(result);
        });
    }

#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    int scan_fixture(const juce::File& bundle) {
        auto result = scan({bundle}, modules, false, {});
        modules = std::move(result.modules);
        save_cache();
        return result.rescanned;
    }
#endif

    void add_folder() {
        chooser = std::make_unique<juce::FileChooser>("Add a VST3 plug-in folder", juce::File{}, "*");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
            [this](const juce::FileChooser& dialog) {
                const auto folder = dialog.getResult();
                if (folder == juce::File{}) return;
                folders.addIfNotAlreadyThere(folder.getFullPathName());
                save_cache();
                refresh(false);
            });
    }

    // Discovered classes in path order, without duplicated identities.
    std::vector<ScanEntry> offers() const {
        std::vector<ScanEntry> result;
        for (const auto& [path, module] : modules)
            for (const auto& entry : module.entries)
                if (std::ranges::find(result, entry.type, &ScanEntry::type) == result.end()) result.push_back(entry);
        return result;
    }

    void failed_to_load(const juce::String& name, const juce::String& error) {
        load_failures.set(name, error);
    }

    juce::String report() const {
        int found = 0;
        juce::String rejected;
        for (const auto& [path, module] : modules) {
            found += static_cast<int>(module.entries.size());
            if (module.error.isNotEmpty()) rejected << path << "\n    " << module.error << "\n";
        }
        juce::String text;
        text << found << " plug-in(s) found in " << static_cast<int>(modules.size()) << " VST3 module(s).\n";
        text << "Searched: installed VST3 locations";
        for (const auto& folder : folders) text << ", " << folder;
        text << ".\n\n";
        if (running) text << "A scan is running.\n\n";
        text << (rejected.isEmpty() ? juce::String("The scanner rejected no modules.\n") : "Rejected by the scanner:\n" + rejected);
        if (load_failures.size()) {
            text << "\nFound but could not load:\n";
            const auto& names = load_failures.getAllKeys();
            const auto& errors = load_failures.getAllValues();
            for (int i = 0; i < names.size(); ++i) text << names[i] << "\n    " << errors[i] << "\n";
        }
        return text;
    }

private:
    static juce::File cache_file() {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("KJ Desktop").getChildFile("vst3-library-v2.xml");
    }

    static Outcome scan(const juce::Array<juce::File>& roots, const Modules& known, bool full, std::stop_token stop,
                        juce::String* status = nullptr, std::mutex* guard = nullptr) {
        Outcome result;
        const auto check = [&] { if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Plug-in scan cancelled"); };
        try {
            const auto files = find_modules(roots, check);
            for (std::size_t i = 0; i < files.size(); ++i) {
                check();
                const auto& file = files[i];
                if (status && guard) {
                    std::scoped_lock lock(*guard);
                    *status = "Scanning plug-ins " + juce::String(static_cast<int>(i + 1)) + " / " +
                              juce::String(static_cast<int>(files.size())) + "   " + file.getFileName();
                }
                Module module;
                module.path = file.getFullPathName();
                const auto binary = module_binary(file);
                module.size = binary.getSize();
                module.modified = binary.getLastModificationTime().toMilliseconds();
                const auto cached = known.find(module.path);
                if (!full && cached != known.end() && cached->second.size == module.size &&
                    cached->second.modified == module.modified) {
                    result.modules.emplace(module.path, cached->second);
                    continue;
                }
                ++result.rescanned;
                try { module.entries = scan_isolated(file, stop); }
                catch (const std::exception& error) {
                    check();
                    module.error = juce::String::fromUTF8(error.what()).substring(0, 256);
                }
                result.modules.emplace(module.path, std::move(module));
            }
        } catch (const std::exception& error) {
            result.cancelled = stop.stop_requested();
            result.error = juce::String::fromUTF8(error.what());
            // A partial search keeps what it did not reach.
            for (const auto& [path, module] : known) result.modules.emplace(path, module);
        }
        return result;
    }

    void timerCallback() override {
        if (!running) return;
        std::optional<Outcome> done;
        juce::String text;
        {
            std::scoped_lock lock(mutex);
            text = progress;
            done = std::move(outcome);
            outcome.reset();
        }
        if (!done) {
            if (text != shown) notify(shown = text, false);
            return;
        }
        running = false;
        shown = {};
        if (worker.joinable()) worker.join();
        if (done->cancelled) return;
        modules = std::move(done->modules);
        save_cache();
        int found = 0, rejected = 0;
        for (const auto& [path, module] : modules) {
            found += static_cast<int>(module.entries.size());
            rejected += module.error.isNotEmpty();
        }
        juce::String summary;
        summary << found << " plug-in(s) ready";
        if (rejected) summary << ", " << rejected << " module(s) rejected: Track > Plug-ins > Scan Report";
        if (done->error.isNotEmpty()) summary << ". " << done->error;
        notify(summary, rejected > 0 || done->error.isNotEmpty());
        if (changed) changed();
    }

    void notify(const juce::String& text, bool error) { if (status) status(text, error); }

    void load_cache() {
        const auto& cache = cache_path;
        const auto bytes = cache.getSize();
        if (bytes <= 0 || bytes > cache_limit) return;
        const auto data = cache.loadFileAsString();
        if (data.contains("<!") || data.contains("<?")) return;
        const auto characters = data.toRawUTF8();
        if (std::count(characters, characters + data.getNumBytesAsUTF8(), '<') > max_cache_elements) return;
        const auto document = juce::parseXML(data);
        if (!document || !document->hasTagName("kj-vst3-library")) return;
        std::size_t total = 0;
        for (const auto* row : document->getChildIterator()) {
            if (row->hasTagName("folder")) {
                const auto path = row->getStringAttribute("path");
                if (juce::File::isAbsolutePath(path)) folders.addIfNotAlreadyThere(path);
                continue;
            }
            if (!row->hasTagName("module")) continue;
            Module module;
            module.path = row->getStringAttribute("path");
            module.size = row->getStringAttribute("size").getLargeIntValue();
            module.modified = row->getStringAttribute("modified").getLargeIntValue();
            module.error = row->getStringAttribute("error").substring(0, 256);
            if (!juce::File::isAbsolutePath(module.path)) continue;
            bool valid = true;
            for (const auto* item : row->getChildIterator()) {
                ScanEntry entry;
                entry.type = item->getStringAttribute("type").toStdString();
                entry.fingerprint = item->getStringAttribute("sha256").toStdString();
                if (++total > max_cached_entries || item->getNumChildElements() || !item->hasTagName("PLUGIN") ||
                    !entry.description.loadFromXml(*item) || entry.description.pluginFormatName != "VST3" ||
                    !entry.type.starts_with("vst3.") || entry.type.size() != 37 || !valid_device_id(entry.type) ||
                    !valid_name(entry.description.name.toStdString()) || entry.fingerprint.size() != 64 ||
                    !juce::String(entry.fingerprint).containsOnly("abcdef0123456789")) {
                    valid = false;
                    break;
                }
                entry.description.fileOrIdentifier = module.path;
                module.entries.push_back(std::move(entry));
            }
            // An invalid record is scanned again.
            if (valid) modules.emplace(module.path, std::move(module));
        }
    }

    void save_cache() {
        juce::XmlElement data("kj-vst3-library");
        for (const auto& folder : folders) data.createNewChildElement("folder")->setAttribute("path", folder);
        for (const auto& [path, module] : modules) {
            auto* row = data.createNewChildElement("module");
            row->setAttribute("path", path);
            row->setAttribute("size", juce::String(module.size));
            row->setAttribute("modified", juce::String(module.modified));
            if (module.error.isNotEmpty()) row->setAttribute("error", module.error);
            for (const auto& entry : module.entries) {
                auto xml = entry.description.createXml();
                xml->setAttribute("type", juce::String(entry.type));
                xml->setAttribute("sha256", juce::String(entry.fingerprint));
                row->addChildElement(xml.release());
            }
        }
        const auto contents = data.toString(juce::XmlElement::TextFormat().withoutHeader());
        const auto& destination = cache_path;
        if (contents.getNumBytesAsUTF8() > static_cast<std::size_t>(cache_limit) ||
            destination.getParentDirectory().createDirectory().failed() || !destination.replaceWithText(contents))
            notify("The plug-in list could not be saved. KJ will scan again next time.", true);
    }

    std::function<void(juce::String, bool)> status;
    std::function<void()> changed;
    juce::File cache_path;
    Modules modules;
    juce::StringArray folders;
    juce::StringPairArray load_failures;
    std::unique_ptr<juce::FileChooser> chooser;
    std::mutex mutex;
    juce::String progress, shown;
    std::optional<Outcome> outcome;
    std::jthread worker;
    bool running{};
};
}
} // namespace kj::vst3
