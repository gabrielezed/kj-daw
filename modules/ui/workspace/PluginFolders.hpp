#pragma once

#include "../core/Text.hpp"
#include "../inspector/DeviceControl.hpp"

#include <functional>
#include <vector>

namespace kj::ui {

// A folder that the plug-in host searches, as its last search left it.
struct PluginFolder {
    enum class State { waiting, found, missing, incomplete };
    juce::String path, problem;
    bool standard{}; // An installed location, which cannot be changed or removed here.
    State state{};
    int plugins{};
    bool operator==(const PluginFolder&) const = default;
};

// The folder list of the plug-in host. Edits are saved and searched by the host and throw when it refuses them.
struct PluginFolderHost {
    std::function<std::vector<PluginFolder>()> list;
    std::function<juce::String()> progress; // Empty while no search runs.
    std::function<void(const juce::File&)> add;
    std::function<void(const juce::String& path, const juce::File& to)> change;
    std::function<void(const juce::String& path)> remove;
};

// #128: every folder searched for plug-ins, with what was found there and the controls that edit the list. It needs
// a width of 560 or more and the preferred height. The owner calls sync regularly.
class PluginFolders final : public juce::Component {
public:
    static constexpr int preferred_height = 420;

    PluginFolders(Theme& appearance, PluginFolderHost connection) : theme(appearance), host(std::move(connection)), back(appearance) {
        setTitle("Plug-in folders");
        back.addAndMakeVisible(scroll);
        scroll.setViewedComponent(&rows, false);
        scroll.setScrollBarsShown(true, false);
        add_button.setTooltip("Search one more folder, and the folders inside it, for VST3 plug-ins");
        add_button.onClick = [this] {
            choose("Choose a folder with VST3 plug-ins", {}, [this](const juce::File& folder) { add(folder); });
        };
        rescan_button.setTooltip("Scan every plug-in again, also those that did not change");
        rescan_button.onClick = [this] { message = {}; if (rescan) rescan(); };
        report_button.setTooltip("Show the plug-ins that were rejected or could not load, and why");
        report_button.onClick = [this] { if (show_report) show_report(); };
        for (auto* button : {&add_button, &rescan_button, &report_button}) back.addAndMakeVisible(button);
        addAndMakeVisible(back);
        display.setTitle("Plug-in folder status");
        addAndMakeVisible(display);
        setSize(640, preferred_height);
        sync();
    }

    // Shows the host's current state and changes nothing when it is the same.
    void sync() {
        auto current = host.list ? host.list() : std::vector<PluginFolder>{};
        if (current != folders) {
            const bool same = std::ranges::equal(current, folders, {}, &PluginFolder::path, &PluginFolder::path);
            folders = std::move(current);
            if (same) for (std::size_t i = 0; i < items.size(); ++i) items[i]->show(folders[i]);
            else rebuild();
        }
        const auto running = host.progress ? host.progress() : juce::String();
        rescan_button.setEnabled(running.isEmpty());
        const auto troubled = std::ranges::count_if(folders, [](const auto& folder) { return attention(folder); });
        if (refused) display.show(message, theme.colors.danger);
        else if (running.isNotEmpty()) display.show(running, theme.colors.accent);
        else if (troubled) display.show(troubled == 1 ? juce::String("1 folder needs attention") :
                                        juce::String(static_cast<int>(troubled)) + " folders need attention", theme.colors.focus);
        else display.show(message.isNotEmpty() ? message : juce::String("All folders are searched when KJ starts"), theme.colors.meter);
    }

    void add(const juce::File& folder) {
        edit([&] { host.add(folder); }, "Added " + folder.getFullPathName());
    }
    void change(const juce::String& path, const juce::File& to) {
        edit([&] { host.change(path, to); }, "Now searching " + to.getFullPathName());
    }
    void remove(const juce::String& path) {
        edit([&] { host.remove(path); }, "No longer searching " + path + ". Its files were not touched");
    }

    void apply_theme() {
        display.colour = {};
        sync();
        repaint();
    }

    void resized() override {
        auto area = getLocalBounds();
        display.setBounds(area.removeFromBottom(34));
        area.removeFromBottom(8);
        back.setBounds(area);
        back.panels = {{back.getLocalBounds(), "Plug-in folders"}};
        auto inner = back.getLocalBounds().withTrimmedTop(ControlPanels::header).reduced(12, 11);
        auto line = inner.removeFromBottom(28);
        add_button.setBounds(line.removeFromLeft(130));
        report_button.setBounds(line.removeFromRight(130));
        line.removeFromRight(8);
        rescan_button.setBounds(line.removeFromRight(130));
        inner.removeFromBottom(10);
        scroll.setBounds(inner);
        arrange();
    }

    std::function<void()> rescan, show_report;

private:
    static constexpr int row_height = 48;

    static bool attention(const PluginFolder& folder) {
        // A standard location that nobody created is not a problem.
        return folder.state == PluginFolder::State::incomplete || (folder.state == PluginFolder::State::missing && !folder.standard);
    }

    struct Row final : juce::Component, juce::SettableTooltipClient {
        Row(PluginFolders& panel, PluginFolder initial) : owner(panel) {
            const auto path = initial.path;
            change.setTitle("Change " + path);
            change.setTooltip("Search another folder instead of this one");
            change.onClick = [this, path] {
                owner.choose("Choose the folder to search instead", juce::File(path),
                             [panel = &owner, path](const juce::File& folder) { panel->change(path, folder); });
            };
            remove.setTitle("Remove " + path);
            remove.setTooltip("Stop searching this folder. Its files stay on the disk");
            // The list is rebuilt by the removal, so this row must not be the one running it.
            remove.onClick = [this, path] {
                juce::MessageManager::callAsync([panel = juce::Component::SafePointer<PluginFolders>(&owner), path] {
                    if (panel) panel->remove(path);
                });
            };
            if (!initial.standard) for (auto* button : {&change, &remove}) addAndMakeVisible(button);
            show(std::move(initial));
        }
        void show(PluginFolder current) {
            if (current == folder) return;
            folder = std::move(current);
            setTooltip(folder.path);
            setTitle(folder.path + ", " + detail());
            repaint();
        }
        juce::String detail() const {
            juce::String line = folder.standard ? "Standard location  /  " : "";
            if (folder.standard && folder.state == PluginFolder::State::missing) return line + "Not on this computer";
            if (folder.state == PluginFolder::State::waiting) return line + "Not searched yet";
            if (folder.state == PluginFolder::State::missing) return line + folder.problem;
            line << folder.plugins << (folder.plugins == 1 ? " plug-in" : " plug-ins");
            return folder.problem.isEmpty() ? line : line + "  /  " + folder.problem;
        }
        void resized() override {
            auto area = getLocalBounds().withTrimmedBottom(4).reduced(8, 8);
            remove.setBounds(area.removeFromRight(76));
            area.removeFromRight(6);
            change.setBounds(area.removeFromRight(84));
        }
        void paint(juce::Graphics& g) override {
            const auto& p = owner.theme.colors;
            const auto area = getLocalBounds().withTrimmedBottom(4);
            g.setColour(p.well);
            g.fillRoundedRectangle(area.toFloat(), 3.0f);
            g.setColour(p.line);
            g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 3.0f, 1.0f);
            const auto tone = folder.state == PluginFolder::State::incomplete ? p.focus :
                              folder.state == PluginFolder::State::found ? p.meter : attention(folder) ? p.danger : p.backdrop;
            const auto lamp = juce::Rectangle<float>(8, 8).withCentre({17.0f, static_cast<float>(area.getCentreY())});
            if (tone != p.backdrop) {
                g.setColour(tone.withAlpha(0.3f));
                g.fillEllipse(lamp.expanded(3.0f));
            }
            g.setColour(tone);
            g.fillEllipse(lamp);
            g.setColour(p.line);
            g.drawEllipse(lamp, 1.0f);
            auto lines = area.withTrimmedLeft(34).withTrimmedRight(folder.standard ? 10 : 182).reduced(0, 4);
            text(g, folder.path, lines.removeFromTop(lines.getHeight() / 2), p.ink, 12.5f, true);
            text(g, detail(), lines, attention(folder) ? tone : p.muted, 11.5f);
        }
        PluginFolders& owner;
        PluginFolder folder;
        juce::TextButton change{"Change..."}, remove{"Remove"};
    };

    // A readout with its lamp, like the display of the Render window.
    struct Display final : juce::Component {
        explicit Display(Theme& appearance) : theme(appearance) {}
        void show(const juce::String& line, juce::Colour lamp) {
            if (line == value && lamp == colour) return;
            value = line;
            colour = lamp;
            setDescription(value);
            repaint();
        }
        void paint(juce::Graphics& g) override {
            g.setColour(theme.colors.backdrop);
            g.fillRoundedRectangle(getLocalBounds().toFloat(), 4.0f);
            g.setColour(theme.colors.line);
            g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 4.0f, 1.0f);
            g.setColour(colour);
            g.fillEllipse(juce::Rectangle<float>(7, 7).withCentre({16.0f, static_cast<float>(getHeight()) / 2.0f}));
            text(g, value, getLocalBounds().withTrimmedLeft(30).withTrimmedRight(10), theme.colors.ink, 12);
        }
        Theme& theme;
        juce::String value;
        juce::Colour colour;
    };

    void edit(const std::function<void()>& action, const juce::String& done) {
        try {
            action();
            message = done;
            refused = false;
        } catch (const std::exception& error) {
            message = error_text(error);
            refused = true;
        }
        sync();
    }

    void choose(const juce::String& title, const juce::File& start, std::function<void(const juce::File&)> use) {
        chooser = std::make_unique<juce::FileChooser>(title, start, "*");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
            [panel = juce::Component::SafePointer<PluginFolders>(this), use = std::move(use)](const juce::FileChooser& dialog) {
                const auto folder = dialog.getResult();
                if (panel && folder != juce::File{}) use(folder);
            });
    }

    void rebuild() {
        const bool focused = rows.hasKeyboardFocus(true);
        items.clear();
        for (const auto& folder : folders) rows.addAndMakeVisible(*items.emplace_back(std::make_unique<Row>(*this, folder)));
        arrange();
        if (focused) add_button.grabKeyboardFocus();
    }

    void arrange() {
        const auto height = static_cast<int>(items.size()) * row_height;
        rows.setSize(scroll.getWidth() - (height > scroll.getHeight() ? scroll.getScrollBarThickness() + 4 : 0), height);
        int top = 0;
        for (auto& item : items) {
            item->setBounds(0, top, rows.getWidth(), row_height);
            top += row_height;
        }
    }

    Theme& theme;
    PluginFolderHost host;
    std::vector<PluginFolder> folders;
    juce::String message;
    bool refused{};
    ControlPanels back;
    juce::Component rows;
    std::vector<std::unique_ptr<Row>> items;
    juce::Viewport scroll;
    juce::TextButton add_button{"Add Folder..."}, rescan_button{"Rescan"}, report_button{"Scan Report..."};
    Display display{theme};
    std::unique_ptr<juce::FileChooser> chooser;
};

} // namespace kj::ui
