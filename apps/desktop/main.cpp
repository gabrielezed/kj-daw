#include "workspace/Workspace.hpp"
#include "examples.hpp"
#include <kj/composition.hpp>

namespace {
class Window final : public juce::DocumentWindow {
public:
    Window(const kj::DeviceCatalog& devices, juce::PropertiesFile* prefs)
        : DocumentWindow("Untitled | KJ", juce::Colours::white, allButtons), preferences(prefs) {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setResizeLimits(850, 600, 8192, 8192);
        auto workspace = std::make_unique<kj::ui::Workspace>(devices, preferences, false, kj::desktop::examples);
        body = workspace.get();
        setContentOwned(workspace.release(), true);
        body->title_changed = [this](juce::String title) { setName(title); };
        centreWithSize(1280, 800);
        if (preferences) restoreWindowStateFromString(preferences->getValue("windowState"));
        setVisible(true);
        body->grabKeyboardFocus();
    }
    void closeButtonPressed() override { close(); }
    void close() {
        body->request_app_close([this] {
            body->stop_live();
            if (preferences) preferences->setValue("windowState", getWindowStateAsString());
            juce::JUCEApplication::getInstance()->quit();
        });
    }
    kj::ui::Workspace& workspace() const { return *body; }
private:
    juce::PropertiesFile* preferences;
    kj::ui::Workspace* body{};
};

class KJApplication final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return "KJ"; }
    const juce::String getApplicationVersion() override { return KJ_VERSION; }

    void initialise(const juce::String& command) override {
        auto args = juce::StringArray::fromTokens(command, true);
        for (auto& arg : args) arg = arg.unquoted();

#ifdef KJ_ENABLE_LIVE_VERIFICATION
        if (args.size() == 2 && args[0] == "--verify-timeline-ui") {
            timeline_verification = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            timeline_verification->verify_timeline_ui(juce::File::getCurrentWorkingDirectory().getChildFile(args[1]),
                [this](bool ok) { setApplicationReturnValue(ok ? 0 : 1); quit(); });
            return;
        }
        if (args.size() == 2 && (args[0] == "--verify-live" || args[0] == "--verify-mcp" ||
                                 args[0] == "--verify-mcp-agent" || args[0] == "--verify-transport" ||
                                 args[0] == "--verify-render-analysis" || args[0] == "--verify-patterns" ||
                                 args[0] == "--verify-timeline" || args[0] == "--verify-production-live" ||
                                 args[0] == "--verify-assets-live" || args[0] == "--verify-rack-live")) {
            kj::ui::Workspace isolated(devices, nullptr, true);
            setApplicationReturnValue(isolated.verify_live(
                juce::File::getCurrentWorkingDirectory().getChildFile(args[1]), args[0]));
            quit();
            return;
        }
#endif
        if (args.size() == 2 && args[0] == "--build-info") {
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1]);
            const auto ok = directory.createDirectory().wasOk() &&
                directory.getChildFile("build-info.txt").replaceWithText(kj::ui::Workspace::build_details());
            setApplicationReturnValue(ok ? 0 : 1);
            quit();
            return;
        }
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        if (args.size() == 3 && args[0] == "--verify-long-export-device") {
            kj::ui::Workspace isolated(devices, nullptr, true);
            const auto directory = juce::File::getCurrentWorkingDirectory();
            setApplicationReturnValue(isolated.verify_long_export_device(directory.getChildFile(args[1]),
                                                                          directory.getChildFile(args[2])));
            quit();
            return;
        }
        if (args.size() == 2 && args[0] == "--verify-assets-ui") {
            asset_verification = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1])
                .getNonexistentChildFile("asset-workspace", "");
            asset_verification->verify_assets_ui(directory,
                [this](bool ok) { setApplicationReturnValue(ok ? 0 : 1); quit(); });
            return;
        }
        if (args.size() == 2 && (args[0] == "--capture" || args[0] == "--verify-ui" || args[0] == "--verify-device" ||
                                 args[0] == "--verify-native" || args[0] == "--verify-production-device" ||
                                 args[0] == "--verify-production-ui" || args[0] == "--verify-rack-ui")) {
            kj::ui::Workspace isolated(devices, nullptr, args[0] == "--verify-production-ui" || args[0] == "--verify-rack-ui");
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1]);
            const auto fixture = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                    .getSiblingFile(kj::desktop::examples[0].file);
            if (args[0] == "--verify-native") {
                setApplicationReturnValue(isolated.verify_native(directory));
                quit();
                return;
            }
            if (args[0] == "--verify-device") {
                setApplicationReturnValue(isolated.verify_device(directory));
                quit();
                return;
            }
            if (args[0] == "--verify-production-device") {
                setApplicationReturnValue(isolated.verify_production_device(directory));
                quit();
                return;
            }
            const auto ok = args[0] == "--verify-rack-ui" ? isolated.verify_channel_rack(directory) :
                args[0] == "--capture" ? isolated.capture(directory, fixture) :
                args[0] == "--verify-production-ui" ? isolated.verify_production(directory) : isolated.verify(directory);
            setApplicationReturnValue(ok ? 0 : 1);
            quit();
            return;
        }
#endif
        juce::PropertiesFile::Options options;
        options.applicationName = "KJ Desktop";
        options.filenameSuffix = "settings";
        options.folderName = "KJ Desktop";
        options.osxLibrarySubFolder = "Application Support";
        properties.setStorageParameters(options);
        window = std::make_unique<Window>(devices, properties.getUserSettings());
        if (args.size() == 1) {
            const auto file = args[0] == "--demo" ? juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                                .getSiblingFile(kj::desktop::examples[0].file)
                                                : juce::File::getCurrentWorkingDirectory().getChildFile(args[0]);
            window->workspace().load(file, args[0] == "--demo");
        }
    }

    void shutdown() override {
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        asset_verification.reset();
#endif
#ifdef KJ_ENABLE_LIVE_VERIFICATION
        timeline_verification.reset();
#endif
        window.reset();
        properties.saveIfNeeded();
    }
    void systemRequestedQuit() override { if (window) window->close(); else quit(); }

private:
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    std::unique_ptr<kj::ui::Workspace> asset_verification;
#endif
    const kj::DeviceCatalog devices = kj::make_application_devices();
    juce::ApplicationProperties properties;
    std::unique_ptr<Window> window;
#ifdef KJ_ENABLE_LIVE_VERIFICATION
    std::unique_ptr<kj::ui::Workspace> timeline_verification;
#endif
};
} // namespace

START_JUCE_APPLICATION(KJApplication)
