#pragma once

#include "Paths.hpp"

#include <juce_data_structures/juce_data_structures.h>

#include <array>

namespace kj::ui {

// The projects opened last and the folders used last on this computer. Preferences, never project content.
class RecentFiles {
public:
    enum class Kind { projects, exports, imports };
    static constexpr int limit = 10;

    explicit RecentFiles(juce::PropertiesFile* preferences) : store(preferences) {
        if (!store) return;
        files.addLines(store->getValue("recentProjects"));
        files.removeEmptyStrings();
        for (std::size_t i = 0; i < keys.size(); ++i) folders[i] = store->getValue(keys[i]);
    }

    const juce::StringArray& projects() const { return files; } // Full paths, the latest first.

    void add(const juce::File& project) {
        const auto path = project.getFullPathName();
        use_folder(Kind::projects, project.getParentDirectory());
        if (!files.isEmpty() && files[0] == path) return;
        files.removeString(path, !juce::File::areFileNamesCaseSensitive());
        files.insert(0, path);
        files.removeRange(limit, files.size());
        save();
    }
    void remove(const juce::String& path) {
        files.removeString(path);
        save();
    }
    void clear() {
        files.clear();
        save();
    }

    void use_folder(Kind kind, const juce::File& folder) {
        auto& last = folders[static_cast<std::size_t>(kind)];
        if (last == folder.getFullPathName()) return;
        last = folder.getFullPathName();
        if (store) store->setValue(keys[static_cast<std::size_t>(kind)], last);
    }

    // Where a file dialog starts: beside the open project, else in the folder used last, else in Documents.
    juce::File start(Kind kind, const std::filesystem::path& project) const {
        const auto& last = folders[static_cast<std::size_t>(kind)];
        for (const auto& folder : {juce_path(project.parent_path()), last.isEmpty() ? juce::File{} : juce::File(last)})
            if (folder != juce::File{} && folder.isDirectory()) return folder;
        return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    }

private:
    void save() {
        if (!store) return;
        store->setValue("recentProjects", files.joinIntoString("\n"));
        store->saveIfNeeded();
    }

    static constexpr std::array keys{"projectFolder", "exportFolder", "importFolder"};
    juce::PropertiesFile* store;
    juce::StringArray files;
    std::array<juce::String, keys.size()> folders;
};

} // namespace kj::ui
