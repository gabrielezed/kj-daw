#pragma once

#include "PluginFolders.hpp"
#include "SettingsPanel.hpp"

namespace kj::ui {

// The folders searched for plug-ins, as a page of Settings. The list belongs to the musician, so it has no defaults.
class PluginSettings final : public SettingsSection {
public:
    PluginSettings(Theme& appearance, PluginFolderHost host) : SettingsSection(appearance, "Plug-ins"), folders(appearance, std::move(host)) {
        back.addAndMakeVisible(folders);
        entries = {{"Plug-in folders", "vst vst3 add change remove rescan scan report path directory", {&folders}}};
        preferred_height = PluginFolders::preferred_height;
        restorable = false;
    }
    void sync() override { folders.sync(); }
    void apply_theme() override { folders.apply_theme(); }
    void resized() override {
        back.setBounds(getLocalBounds());
        folders.setBounds(back.getLocalBounds());
    }
    PluginFolders folders;
};

} // namespace kj::ui
