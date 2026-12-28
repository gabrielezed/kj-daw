#pragma once

#include "FolderList.hpp"
#include "SettingsPanel.hpp"

namespace kj::ui {

// The folders searched for plug-ins or for sounds, as a page of Settings. The list belongs to the musician, so it has
// no defaults.
class FolderSettings final : public SettingsSection {
public:
    FolderSettings(Theme& appearance, const juce::String& name, const juce::String& search, FolderHost host, const FolderWords& words)
        : SettingsSection(appearance, name), folders(appearance, std::move(host), words) {
        back.addAndMakeVisible(folders);
        entries = {{words.title, search + " add change remove rescan scan path directory", {&folders}}};
        preferred_height = FolderList::preferred_height;
        restorable = false;
    }
    void sync() override { folders.sync(); }
    void apply_theme() override { folders.apply_theme(); }
    void resized() override {
        back.setBounds(getLocalBounds());
        folders.setBounds(back.getLocalBounds());
    }
    FolderList folders;
};

} // namespace kj::ui
