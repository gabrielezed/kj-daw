#pragma once

#include "folders.hpp"
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace kj::vst3 {
namespace {
constexpr juce::int64 cache_limit = 16 * 1024 * 1024;
constexpr std::size_t max_scan_modules = 4096; // In all folders together.
constexpr std::size_t max_cached_entries = 8192;
constexpr int max_cache_elements = 16384;

// One VST3 module as last scanned: its classes, or why the scanner rejected it.
struct Module {
    juce::String path, error;
    juce::int64 size{}, modified{};
    std::vector<ScanEntry> entries;
    bool present{true}; // False while its folder is missing. The record spares a new scan when the folder returns.
};
using Modules = std::map<juce::String, Module>;

struct Outcome {
    Modules modules;
    std::vector<SearchedFolder> folders;
    juce::String error;
    bool cancelled{};
    int rescanned{};
};

juce::File module_binary(const juce::File& bundle) {
    try { return binary_file(bundle); }
    catch (const Error&) { return bundle; }
}

bool within(const juce::File& file, const juce::File& folder) { return file == folder || file.isAChildOf(folder); }

// Scans in the background and keeps a cache keyed by module path, size and modification time, so only new or
// changed modules start the constrained scanner process. Nothing is loaded into KJ here: the host loads a
// discovered plug-in when it is first chosen or when an open project needs it.
class Library final : private juce::Timer {
public:
    Library(std::function<void(juce::String, bool)> on_status, std::function<void()> on_changed,
            const juce::File& storage = settings_folder(), juce::Array<juce::File> installed = default_locations())
        : status(std::move(on_status)), changed(std::move(on_changed)), cache_path(storage.getChildFile("vst3-library-v2.xml")),
          folders_path(storage.getChildFile("plugin-folders.xml")), standard(std::move(installed)) {
        load_cache();
        load_folders();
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
        start(full);
    }

#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    // Completes the running search without a message loop and returns how many modules it scanned.
    int finish() {
        while (running) {
            if (worker.joinable()) worker.join();
            timerCallback();
        }
        return rescanned;
    }
#endif

    std::vector<SearchedFolder> folders() const {
        std::vector<SearchedFolder> result;
        const auto add = [&](const juce::String& path, bool installed) {
            const auto known = std::ranges::find(searched, path, &SearchedFolder::path);
            auto& folder = result.emplace_back(known == searched.end() ? SearchedFolder{} : *known);
            folder.path = path;
            folder.standard = installed;
        };
        for (const auto& folder : standard) add(folder.getFullPathName(), true);
        for (const auto& folder : custom) add(folder, false);
        return result;
    }

    void add_folder(const juce::File& folder) {
        require_new(folder);
        if (custom.size() >= max_custom_folders) throw Error(ErrorCode::limit, "KJ searches at most 32 added folders");
        auto next = custom;
        next.add(folder.getFullPathName());
        use_folders(std::move(next));
    }

    void change_folder(const juce::String& path, const juce::File& to) {
        const auto index = custom.indexOf(path);
        if (index < 0) throw Error(ErrorCode::missing, "This folder is no longer in the list");
        if (juce::File(path) == to) return;
        require_new(to);
        auto next = custom;
        next.set(index, to.getFullPathName());
        use_folders(std::move(next));
    }

    void remove_folder(const juce::String& path) {
        auto next = custom;
        next.removeString(path);
        if (next.size() == custom.size()) throw Error(ErrorCode::missing, "This folder is no longer in the list");
        use_folders(std::move(next));
    }

    juce::String scan_progress() const {
        if (!running) return {};
        std::scoped_lock lock(mutex);
        return progress;
    }

    // Discovered classes in path order, without duplicated identities.
    std::vector<ScanEntry> offers() const {
        std::vector<ScanEntry> result;
        for (const auto& [path, module] : modules)
            for (const auto& entry : module.entries)
                if (module.present && std::ranges::find(result, entry.type, &ScanEntry::type) == result.end()) result.push_back(entry);
        return result;
    }

    void failed_to_load(const juce::String& name, const juce::String& error) {
        load_failures.set(name, error);
    }

    juce::String report() const {
        int found = 0, present = 0;
        juce::String rejected;
        for (const auto& [path, module] : modules) {
            if (!module.present) continue;
            ++present;
            found += static_cast<int>(module.entries.size());
            if (module.error.isNotEmpty()) rejected << path << "\n    " << module.error << "\n";
        }
        juce::String text;
        text << found << " plug-in(s) found in " << present << " VST3 module(s).\n";
        if (list_problem.isNotEmpty()) text << list_problem << "\n";
        text << "\nSearched folders:\n";
        for (const auto& folder : folders()) {
            text << folder.path << (folder.standard ? " (standard location)\n" : "\n");
            if (folder.problem.isNotEmpty()) text << "    " << folder.problem << "\n";
        }
        text << "\n";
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
    static juce::File settings_folder() {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("KJ Desktop");
    }

    void start(bool full) {
        if (worker.joinable()) worker.join();
        auto roots = standard;
        for (const auto& folder : custom) roots.addIfNotAlreadyThere(juce::File(folder));
        running = true;
        scanning_all = full;
        {
            std::scoped_lock lock(mutex);
            progress = "Looking for plug-ins...";
            outcome.reset();
        }
        worker = std::jthread([this, roots, known = modules, full](std::stop_token stop) {
            auto result = scan(roots, known, full, stop, progress, mutex);
            std::scoped_lock lock(mutex);
            outcome = std::move(result);
        });
    }

    void require_new(const juce::File& folder) const {
        if (!folder.isDirectory()) throw Error(ErrorCode::missing, "This folder does not exist");
        for (const auto& item : folders())
            if (juce::File(item.path) == folder) throw Error(ErrorCode::conflict, "KJ already searches this folder");
    }

    void use_folders(juce::StringArray next) {
        if (!write_folder_list(folders_path, next)) throw Error(ErrorCode::io, "The folder list could not be saved. Nothing changed");
        custom = std::move(next);
        folders_stored = true;
        list_problem = {};
        if (!running) {
            start(false);
            return;
        }
        // What the running search already scanned is kept, then the new list is searched.
        again = true;
        worker.request_stop();
    }

    // Folders of earlier versions are in the scan cache, which load_cache read into `custom`.
    void load_folders() {
        if (auto stored = read_folder_list(folders_path)) {
            custom = std::move(*stored);
            return;
        }
        if (folders_path.existsAsFile()) {
            const auto copy = folders_path.getSiblingFile("plugin-folders.damaged.xml");
            folders_path.copyFileTo(copy);
            list_problem = "The list of added plug-in folders was damaged. Add them again in Track > Plug-ins > Plug-in Folders. A copy is in " +
                           copy.getFullPathName();
        }
        if (!custom.isEmpty()) folders_stored = write_folder_list(folders_path, custom);
    }

    static Outcome scan(const juce::Array<juce::File>& roots, const Modules& known, bool full, std::stop_token stop,
                        juce::String& status, std::mutex& guard) {
        Outcome result;
        const auto check = [&] { if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Plug-in scan cancelled"); };
        try {
            std::vector<juce::File> files;
            std::set<juce::File> listed; // Folders may overlap.
            for (const auto& root : roots) {
                auto search = search_folder(root, check);
                for (auto& file : search.modules) {
                    if (listed.contains(file)) continue;
                    if (files.size() == max_scan_modules) {
                        search.state = SearchedFolder::State::incomplete;
                        search.problem = "Only partly searched: KJ lists at most 4,096 VST3 modules in all folders";
                        break;
                    }
                    listed.insert(file);
                    files.push_back(std::move(file));
                }
                SearchedFolder folder;
                folder.path = root.getFullPathName();
                folder.state = search.state;
                folder.problem = search.problem;
                result.folders.push_back(std::move(folder));
            }
            for (std::size_t i = 0; i < files.size(); ++i) {
                check();
                const auto& file = files[i];
                {
                    std::scoped_lock lock(guard);
                    status = "Scanning plug-ins " + juce::String(static_cast<int>(i + 1)) + " / " +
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
                    result.modules.emplace(module.path, cached->second).first->second.present = true;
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
            // A missing folder keeps its records without offering them. A partial search keeps what it did not reach.
            for (auto& folder : result.folders) {
                const juce::File root(folder.path);
                if (folder.state != SearchedFolder::State::found)
                    for (const auto& [path, module] : known) {
                        const juce::File file(path);
                        if (!within(file, root)) continue;
                        const bool present = file.exists();
                        if (present || folder.state == SearchedFolder::State::missing)
                            if (const auto [kept, added] = result.modules.emplace(path, module); added) kept->second.present = present;
                    }
                for (const auto& [path, module] : result.modules)
                    if (module.present && within(juce::File(path), root)) folder.plugins += static_cast<int>(module.entries.size());
            }
        } catch (const std::exception& error) {
            result.cancelled = stop.stop_requested();
            result.error = juce::String::fromUTF8(error.what());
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
        if (done->cancelled && !again) return;
        modules = std::move(done->modules);
        rescanned = done->rescanned;
        if (std::exchange(again, false)) {
            start(scanning_all);
            return;
        }
        if (done->error.isEmpty()) searched = std::move(done->folders);
        save_cache();
        int found = 0, rejected = 0;
        for (const auto& [path, module] : modules) {
            if (!module.present) continue;
            found += static_cast<int>(module.entries.size());
            rejected += module.error.isNotEmpty();
        }
        juce::String summary;
        summary << found << " plug-in(s) ready";
        if (rejected) summary << ", " << rejected << " module(s) rejected: Track > Plug-ins > Scan Report";
        // A standard location that nobody created is not a problem.
        juce::StringArray problems;
        for (const auto& folder : folders())
            if (folder.problem.isNotEmpty() && !(folder.standard && folder.state == SearchedFolder::State::missing))
                problems.add(folder.path + ": " + folder.problem);
        if (problems.size() == 1) summary << ". " << problems[0];
        else if (!problems.isEmpty()) summary << ". " << problems.size() << " folders need attention: Track > Plug-ins > Plug-in Folders";
        for (const auto& extra : {done->error, list_problem})
            if (extra.isNotEmpty()) summary << ". " << extra;
        notify(summary, rejected > 0 || !problems.isEmpty() || done->error.isNotEmpty() || list_problem.isNotEmpty());
        if (changed) changed();
    }

    void notify(const juce::String& text, bool error) { if (status) status(text, error); }

    void load_cache() {
        const auto document = read_xml(cache_path, cache_limit, max_cache_elements, "kj-vst3-library");
        if (!document) return;
        std::size_t total = 0;
        for (const auto* row : document->getChildIterator()) {
            if (row->hasTagName("folder")) {
                const auto path = row->getStringAttribute("path");
                if (juce::File::isAbsolutePath(path)) custom.addIfNotAlreadyThere(path);
                continue;
            }
            if (!row->hasTagName("module")) continue;
            Module module;
            module.path = row->getStringAttribute("path");
            module.size = row->getStringAttribute("size").getLargeIntValue();
            module.modified = row->getStringAttribute("modified").getLargeIntValue();
            module.error = row->getStringAttribute("error").substring(0, 256);
            module.present = !row->getBoolAttribute("missing");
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
        // Only until the folders of an earlier version have a file of their own.
        if (!folders_stored)
            for (const auto& folder : custom) data.createNewChildElement("folder")->setAttribute("path", folder);
        for (const auto& [path, module] : modules) {
            auto* row = data.createNewChildElement("module");
            row->setAttribute("path", path);
            row->setAttribute("size", juce::String(module.size));
            row->setAttribute("modified", juce::String(module.modified));
            if (module.error.isNotEmpty()) row->setAttribute("error", module.error);
            if (!module.present) row->setAttribute("missing", true);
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
    juce::File cache_path, folders_path;
    Modules modules;
    juce::Array<juce::File> standard;
    juce::StringArray custom;
    std::vector<SearchedFolder> searched; // As the last completed search left them.
    juce::String list_problem;
    juce::StringPairArray load_failures;
    mutable std::mutex mutex;
    juce::String progress, shown;
    std::optional<Outcome> outcome;
    std::jthread worker;
    int rescanned{};
    bool running{}, scanning_all{}, again{}, folders_stored{true};
};
}
} // namespace kj::vst3
