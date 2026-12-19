#pragma once

#include "internal.hpp"
#include <chrono>
#include <mutex>
#include <thread>

namespace kj::vst3 {
namespace {
constexpr std::size_t cache_limit = 512 * 1024;
constexpr std::size_t max_scan_modules = 128;

class ScanPanel final : public juce::Component, private juce::Timer, private juce::ListBoxModel {
public:
    explicit ScanPanel(Host& host) : host(host) {
        for (auto* component : std::initializer_list<juce::Component*>{
                 &standard, &choose, &cancel, &admit, &summary, &list, &details}) addAndMakeVisible(component);
        summary.setTitle("Scan progress");
        details.setTitle("Scan failures");
        details.setReadOnly(true);
        details.setMultiLine(true);
        details.setScrollbarsShown(true);
        list.setModel(this);
        list.setTitle("Discovered instruments and effects");
        admit.setEnabled(false);
        cancel.setEnabled(false);
        standard.onClick = [this] { start(default_locations()); };
        choose.onClick = [this] {
            chooser = std::make_unique<juce::FileChooser>("Select a VST3 module or installation folder", juce::File{}, "*");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles |
                                 juce::FileBrowserComponent::canSelectDirectories,
                [guard = SafePointer<ScanPanel>(this)](const auto& chooser) {
                    if (guard && chooser.getResult() != juce::File{}) guard->start({chooser.getResult()});
                });
        };
        cancel.onClick = [this] { worker.request_stop(); cancel.setEnabled(false); };
        admit.onClick = [this] { confirm(); };
        load_cache();
        setSize(700, 500);
        startTimerHz(12);
    }

    ~ScanPanel() override {
        stopTimer();
        worker.request_stop();
        if (worker.joinable()) worker.join();
        list.setModel(nullptr);
    }

    void resized() override {
        auto area = getLocalBounds().reduced(12);
        auto buttons = area.removeFromTop(34);
        standard.setBounds(buttons.removeFromLeft(200).reduced(2));
        choose.setBounds(buttons.removeFromLeft(160).reduced(2));
        cancel.setBounds(buttons.removeFromRight(100).reduced(2));
        summary.setBounds(area.removeFromTop(30));
        admit.setBounds(area.removeFromBottom(34).removeFromLeft(240).reduced(2));
        details.setBounds(area.removeFromBottom(125).reduced(0, 4));
        list.setBounds(area);
    }

private:
    struct Result {
        std::vector<ScanEntry> entries;
        juce::String status, failures;
        bool finished{}, cancelled{};
    };

    static juce::File cache_file() {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("KJ Desktop").getChildFile("vst3-discovery-v1.xml");
    }

    void load_cache() {
        const auto cache = cache_file();
        const auto bytes = cache.getSize();
        if (bytes <= 0 || bytes > static_cast<juce::int64>(cache_limit)) return;
        const auto data = cache.loadFileAsString();
        if (data.contains("<!") || data.contains("<?") || data.getNumBytesAsUTF8() > cache_limit) return;
        const auto characters = data.toRawUTF8();
        if (std::count(characters, characters + data.getNumBytesAsUTF8(), '<') > 1024) return;
        const auto document = juce::parseXML(data);
        if (!document || !document->hasTagName("kj-vst3-cache") || document->getNumChildElements() > 256) return;
        for (const auto* row : document->getChildIterator()) {
            ScanEntry entry;
            entry.type = row->getStringAttribute("type").toStdString();
            entry.fingerprint = row->getStringAttribute("sha256").toStdString();
            if (row->getNumChildElements() || !entry.description.loadFromXml(*row) ||
                entry.description.pluginFormatName != "VST3" ||
                !entry.type.starts_with("vst3.") || entry.type.size() != 37 || !valid_device_id(entry.type) ||
                !valid_name(entry.description.name.toStdString()) || entry.fingerprint.size() != 64) continue;
            entries.push_back(std::move(entry));
        }
        summary.setText("Cached discoveries. Each binary is checked again before admission.", juce::dontSendNotification);
        list.updateContent();
    }

    void save_cache() {
        juce::XmlElement data("kj-vst3-cache");
        for (const auto& row : entries) {
            auto xml = row.description.createXml();
            xml->setAttribute("type", juce::String(row.type));
            xml->setAttribute("sha256", juce::String(row.fingerprint));
            data.addChildElement(xml.release());
        }
        const auto contents = data.toString(juce::XmlElement::TextFormat().withoutHeader());
        const auto destination = cache_file();
        if (contents.getNumBytesAsUTF8() > cache_limit || destination.getParentDirectory().createDirectory().failed() ||
            !destination.replaceWithText(contents))
            details.setText(details.getText() + "\nThe discovery cache could not be saved.");
    }

    int getNumRows() override { return static_cast<int>(entries.size()); }

    void paintListBoxItem(int row, juce::Graphics& graphics, int width, int height, bool selected) override {
        if (row < 0 || row >= getNumRows()) return;
        if (selected) graphics.fillAll(juce::Colours::lightblue);
        graphics.setColour(juce::Colours::black);
        const auto& entry = entries[static_cast<std::size_t>(row)].description;
        graphics.drawFittedText(juce::String(entry.isInstrument ? "Instrument  " : "Effect  ") + entry.name + "  /  " +
                                    entry.manufacturerName + "  " + entry.version,
                                6, 0, width - 12, height, juce::Justification::centredLeft, 1);
    }

    void selectedRowsChanged(int row) override { admit.setEnabled(!running && row >= 0 && row < getNumRows()); }

    void confirm() {
        const auto selected = list.getSelectedRow();
        if (selected < 0 || selected >= getNumRows()) return;
        const auto entry = entries[static_cast<std::size_t>(selected)];
        juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::WarningIcon,
            entry.description.isInstrument ? "Allow this instrument for this KJ session?" : "Allow this effect for this KJ session?",
            entry.description.name + "\n" + entry.description.fileOrIdentifier +
            "\nSHA-256 " + juce::String(entry.fingerprint) +
            "\n\nAllowing this plug-in runs its code inside KJ. Only allow binaries you trust. Instruments reporting an infinite tail use a five-second export cutoff.",
            "Allow for this session", "Cancel", this,
            juce::ModalCallbackFunction::create([guard = SafePointer<ScanPanel>(this), entry](int allow) {
                if (!guard || allow != 1) return;
                try {
                    guard->host.admit(entry);
                    guard->summary.setText(entry.description.name + (entry.description.isInstrument ? " is available in Track Instrument." : " is available in the FX chain of every track and group."), juce::dontSendNotification);
                } catch (const std::exception& error) {
                    guard->summary.setText(error.what(), juce::dontSendNotification);
                }
            }));
    }

    void start(juce::Array<juce::File> roots) {
        if (running) return;
        if (worker.joinable()) worker.join();
        result = {};
        running = true;
        standard.setEnabled(false);
        choose.setEnabled(false);
        admit.setEnabled(false);
        cancel.setEnabled(true);
        summary.setText("Finding VST3 modules...", juce::dontSendNotification);
        details.setText({});
        worker = std::jthread([this, roots = std::move(roots)](std::stop_token stop) {
            Result scanned;
            try {
                std::vector<juce::File> modules;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
                const auto check = [&] {
                    if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Scan cancelled");
                    if (std::chrono::steady_clock::now() >= deadline)
                        throw Error(ErrorCode::limit, "Scan reached its three-minute limit");
                };
                unsigned visited = 0;
                const auto walk = [&](const auto& self, const juce::File& path, unsigned depth) -> void {
                    check();
                    if (++visited > 16384 || depth > 16)
                        throw Error(ErrorCode::limit, "Folder search exceeded the scan limit. Choose a narrower folder.");
                    const auto flags = GetFileAttributesW(path.getFullPathName().toWideCharPointer());
                    if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return;
                    if (path.hasFileExtension("vst3")) {
                        if (std::ranges::find(modules, path) == modules.end()) modules.push_back(path);
                        if (modules.size() > max_scan_modules)
                            throw Error(ErrorCode::limit, "More than 128 modules found. Choose a narrower folder.");
                    } else if (flags & FILE_ATTRIBUTE_DIRECTORY) {
                        for (const auto& child : juce::RangedDirectoryIterator(path, false, "*",
                                 juce::File::findFilesAndDirectories, juce::File::FollowSymlinks::no))
                            self(self, child.getFile(), depth + 1);
                    }
                };
                for (const auto& path : roots) walk(walk, path, 0);
                for (std::size_t i = 0; i < modules.size(); ++i) {
                    check();
                    const auto& file = modules[i];
                    {
                        std::scoped_lock lock(mutex);
                        result.status = "Scanning " + juce::String(static_cast<int>(i + 1)) + " / " +
                            juce::String(static_cast<int>(modules.size())) + "   " + file.getFileName();
                    }
                    try {
                        auto found = scan_isolated(file, stop);
                        if (scanned.entries.size() + found.size() > 256)
                            throw Error(ErrorCode::limit, "Discovery result limit reached");
                        for (auto& item : found) scanned.entries.push_back(std::move(item));
                    } catch (const std::exception& error) {
                        scanned.failures += file.getFullPathName() + "  /  " + error.what() + "\n";
                    }
                }
                check();
                scanned.status = juce::String(static_cast<int>(scanned.entries.size())) +
                    " plug-in(s) discovered. Select one to review and allow it.";
            } catch (const std::exception& error) {
                scanned.cancelled = true;
                scanned.status = error.what();
            }
            scanned.finished = true;
            std::scoped_lock lock(mutex);
            result = std::move(scanned);
        });
    }

    void timerCallback() override {
        if (!running) return;
        Result complete;
        {
            std::scoped_lock lock(mutex);
            summary.setText(result.status, juce::dontSendNotification);
            if (!result.finished) return;
            complete = std::move(result);
        }
        running = false;
        details.setText(complete.failures.isEmpty() ? "No scan failures." : complete.failures);
        if (!complete.cancelled) {
            entries = std::move(complete.entries);
            list.deselectAllRows();
            list.updateContent();
            save_cache();
        }
        standard.setEnabled(true);
        choose.setEnabled(true);
        cancel.setEnabled(false);
        selectedRowsChanged(list.getSelectedRow());
    }

    Host& host;
    juce::TextButton standard{"Scan installed locations"}, choose{"Select location..."}, cancel{"Cancel"},
        admit{"Review and allow plug-in..."};
    juce::Label summary;
    juce::ListBox list;
    juce::TextEditor details;
    std::unique_ptr<juce::FileChooser> chooser;
    std::vector<ScanEntry> entries;
    std::mutex mutex;
    Result result;
    std::jthread worker;
    bool running{};
};

class ScanWindow final : public juce::DocumentWindow {
public:
    explicit ScanWindow(Host& host)
        : DocumentWindow("Plugin Instruments", juce::Colours::white, closeButton) {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setResizeLimits(540, 380, 2400, 1600);
        setContentOwned(new ScanPanel(host), true);
        centreWithSize(getWidth(), getHeight());
    }
    void closeButtonPressed() override { setVisible(false); }
};
}
} // namespace kj::vst3
