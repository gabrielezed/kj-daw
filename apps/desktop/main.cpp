#include "workspace/Workspace.hpp"
#include "core/FloatingWindow.hpp"
#include "workspace/AudioImport.hpp"
#include "panels.hpp"
#include <kj/composition.hpp>
#include <kj/media_services.hpp>
#include <kj/preset_library.hpp>
#include <algorithm>
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
int verify_compensation();
int verify_live_tools(const juce::File& shipped, bool write);
int verify_continuity();
#endif
#ifdef KJ_VST3_HOST
#include "host.hpp"
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
int verify_isolation(const juce::StringArray&);
int verify_vst3(const juce::File&, juce::File);
int verify_external_vst3(const juce::File&, juce::File);
int verify_vst3_effect(const juce::File&, juce::File);
int verify_vst3_folders(const juce::File& instrument, const juce::File& effect, juce::File);
int verify_external_effect(const juce::File&, juce::File);
int verify_effect_determinism(const juce::File&, juce::File);
#endif
#endif
#ifdef KJ_CLAP_HOST
#include "clap_library.hpp"
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
int verify_clap_scan(const juce::File& instrument, const juce::File& effect, juce::File directory);
int verify_clap_workflow(const juce::File& instrument, const juce::File& effect, juce::File directory);
int verify_clap_isolation(const juce::File& instrument, const juce::File& effect, juce::File directory);
int verify_clap_editor(const juce::File& instrument, const juce::File& effect, juce::File directory);
#endif
#endif

namespace {
class Window final : public juce::DocumentWindow {
public:
    Window(const kj::DeviceCatalog& devices, juce::PropertiesFile* prefs)
        : DocumentWindow("Untitled | KJ", juce::Colours::white, allButtons), preferences(prefs) {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setResizeLimits(850, 600, 8192, 8192);
        auto workspace = std::make_unique<kj::ui::Workspace>(devices, preferences);
        body = workspace.get();
        setContentOwned(workspace.release(), true);
        body->title_changed = [this](juce::String title) { setName(title); };
        centreWithSize(1280, 800);
        if (preferences) restoreWindowStateFromString(preferences->getValue("windowState"));
    }
    // The window stays hidden behind the splash until it can be used.
    void present() {
        setVisible(true);
        kj::ui::set_main_window(this);
        toFront(true);
        body->grabKeyboardFocus();
    }
    ~Window() override { kj::ui::set_main_window(nullptr); }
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
        // Keep verification workspaces off this frame. MSVC Debug reserves their
        // combined stack space even for early-exit modes that never open a window.
        juce::LookAndFeel::setDefaultLookAndFeel(&secondary_alerts);
        auto args = juce::StringArray::fromTokens(command, true);
        for (auto& arg : args) arg = arg.unquoted();
#ifdef KJ_CLAP_HOST
        if (!args.isEmpty() && (args[0] == "--clap-processor-child" || args[0] == "--clap-editor-child")) {
            setApplicationReturnValue(kj::clap::processor_child(args));
            quit();
            return;
        }
        if (args.size() == 2 && args[0] == "--scan-clap-child") {
            setApplicationReturnValue(kj::clap::write_scan_child_response(juce::File(args[1])));
            quit();
            return;
        }
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        if (args.size() == 4 && args[0] == "--verify-clap-scan") {
            setApplicationReturnValue(verify_clap_scan(juce::File(args[1]), juce::File(args[2]), juce::File(args[3])));
            quit();
            return;
        }
        if (args.size() == 4 && args[0] == "--verify-clap-workflow") {
            setApplicationReturnValue(verify_clap_workflow(juce::File(args[1]), juce::File(args[2]), juce::File(args[3])));
            quit();
            return;
        }
        if (args.size() == 4 && args[0] == "--verify-clap-isolation") {
            setApplicationReturnValue(verify_clap_isolation(juce::File(args[1]), juce::File(args[2]), juce::File(args[3])));
            quit();
            return;
        }
        if (args.size() == 4 && args[0] == "--verify-clap-editor") {
            setApplicationReturnValue(verify_clap_editor(juce::File(args[1]), juce::File(args[2]), juce::File(args[3])));
            quit();
            return;
        }
#endif
#endif
#ifdef KJ_VST3_HOST
        if (!args.isEmpty() && (args[0] == "--vst3-processor-child" || args[0] == "--vst3-editor-child")) {
            setApplicationReturnValue(kj::vst3::processor_child(args));
            quit();
            return;
        }
        if (args.size() == 2 && args[0] == "--scan-vst3-child") {
            setApplicationReturnValue(kj::vst3::write_scan_child_response(juce::File(args[1])));
            quit();
            return;
        }
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        if (!args.isEmpty() && (args[0] == "--verify-isolation" || args[0] == "--isolation-probe-child" || args[0] == "--isolation-outsider")) {
            setApplicationReturnValue(verify_isolation(args));
            quit();
            return;
        }
        if (args.size() == 4 && args[0] == "--verify-vst3-folders") {
            setApplicationReturnValue(verify_vst3_folders(juce::File(args[1]), juce::File(args[2]), juce::File(args[3])));
            quit();
            return;
        }
        if (args.size() == 3 && (args[0] == "--verify-vst3" || args[0] == "--verify-external-vst3" ||
                                 args[0] == "--verify-vst3-effect" || args[0] == "--verify-external-effect" ||
                                 args[0] == "--verify-effect-determinism")) {
            const auto verify = args[0] == "--verify-vst3" ? verify_vst3 :
                                args[0] == "--verify-vst3-effect" ? verify_vst3_effect :
                                args[0] == "--verify-effect-determinism" ? verify_effect_determinism :
                                args[0] == "--verify-external-effect" ? verify_external_effect : verify_external_vst3;
            setApplicationReturnValue(verify(juce::File(args[1]), juce::File(args[2])));
            quit();
            return;
        }
#endif
#endif

#if defined(KJ_VST3_HOST) && defined(KJ_ENABLE_LIVE_VERIFICATION)
        if (args.size() == 2 && (args[0] == "--verify-vst3-live" || args[0] == "--verify-effect-live" ||
                                 args[0] == "--verify-vst3-interaction")) {
            const juce::File directory(args[1]);
            try {
                auto discovered = kj::vst3::scan_isolated(juce::File(directory.getChildFile("bundle-path.txt").loadFileAsString().trim()), {});
                if (discovered.size() != 1) throw std::runtime_error("Expected one controlled instrument");
                kj::vst3::Host adapter(devices);
                const auto type = adapter.admit(discovered.front());
                if (args[0] == "--verify-effect-live") {
                    auto effects = kj::vst3::scan_isolated(juce::File(directory.getChildFile("effect-path.txt").loadFileAsString().trim()), {});
                    if (effects.size() != 1 || effects.front().description.isInstrument)
                        throw std::runtime_error("Expected one controlled effect");
                    const auto effect_type = adapter.admit(effects.front());
                    auto workspace = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
                    workspace->set_device_editor([&](auto* provider) { return adapter.has_editor(provider); },
                        [&](const auto& state, auto commit, auto audition, auto report) {
                            return adapter.open_editor(state, nullptr, std::move(commit), std::move(audition), std::move(report));
                        });
                    setApplicationReturnValue(workspace->verify_effect_live(directory, type, effect_type));
                    quit();
                    return;
                }
                auto isolated = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
                isolated->set_device_editor([&](auto* provider) { return adapter.has_editor(provider); },
                    [&](const auto& state, auto commit, auto audition, auto report) {
                        return adapter.open_editor(state, nullptr, std::move(commit), std::move(audition), std::move(report));
                    });
                setApplicationReturnValue(args[0] == "--verify-vst3-live" ? isolated->verify_vst3_live(directory) :
                    isolated->verify_instrument_interaction(directory, type));
            } catch (const std::exception& error) {
                directory.getChildFile("desktop-live.txt").replaceWithText(error.what());
                setApplicationReturnValue(1);
            }
            quit();
            return;
        }
#endif
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        if (args.size() == 1 && args[0] == "--verify-compensation") {
            setApplicationReturnValue(verify_compensation());
            quit();
            return;
        }
        if (args.size() == 2 && (args[0] == "--verify-live-tools" || args[0] == "--write-live-tools")) {
            setApplicationReturnValue(verify_live_tools(juce::File::getCurrentWorkingDirectory().getChildFile(args[1]),
                                                        args[0] == "--write-live-tools"));
            quit();
            return;
        }
        if (args.size() == 2 && (args[0] == "--verify-recording" || args[0] == "--verify-recording-device")) {
            auto isolated = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1]);
            setApplicationReturnValue(args[0] == "--verify-recording" ? isolated->verify_recording(directory)
                                                                      : isolated->verify_recording_device(directory));
            quit();
            return;
        }
        if (args.size() == 1 && args[0] == "--verify-continuity") {
            setApplicationReturnValue(verify_continuity());
            quit();
            return;
        }
#endif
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
                                 args[0] == "--verify-history-live" || args[0] == "--verify-assets-live" ||
                                 args[0] == "--verify-rack-live" || args[0] == "--verify-import-live" ||
                                 args[0] == "--verify-files-live")) {
            auto isolated = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            setApplicationReturnValue(isolated->verify_live(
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
            auto isolated = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            const auto directory = juce::File::getCurrentWorkingDirectory();
            setApplicationReturnValue(isolated->verify_long_export_device(directory.getChildFile(args[1]),
                                                                          directory.getChildFile(args[2])));
            quit();
            return;
        }
        if (args.size() >= 2 && args[0] == "--verify-multicore") {
            auto isolated = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            setApplicationReturnValue(isolated->verify_multicore(
                juce::File::getCurrentWorkingDirectory().getChildFile(args[1])));
            quit();
            return;
        }
        if (args.size() >= 3 && args[0] == "--verify-multicore-device") {
            auto isolated = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            const auto seconds = args[2].getDoubleValue();
            const auto minutes = args.size() > 3 ? args[3].getDoubleValue() : 0.0;
            setApplicationReturnValue(isolated->verify_multicore_device(
                juce::File::getCurrentWorkingDirectory().getChildFile(args[1]), seconds, minutes));
            quit();
            return;
        }
        if (args.size() == 2 && args[0] == "--verify-opening") {
            async_verification = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            async_verification->verify_opening(devices, juce::File::getCurrentWorkingDirectory().getChildFile(args[1]),
                [this](bool ok) { setApplicationReturnValue(ok ? 0 : 1); quit(); });
            return;
        }
        if (args.size() == 2 && args[0] == "--verify-assets-ui") {
            async_verification = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1])
                .getNonexistentChildFile("asset-workspace", "");
            async_verification->verify_assets_ui(directory,
                [this](bool ok) { setApplicationReturnValue(ok ? 0 : 1); quit(); });
            return;
        }
        if (args.size() == 2 && args[0] == "--verify-sample-ui") {
            async_verification = std::make_unique<kj::ui::Workspace>(devices, nullptr, true);
            async_verification->verify_sample_analysis(juce::File::getCurrentWorkingDirectory().getChildFile(args[1]),
                [this](bool ok) { setApplicationReturnValue(ok ? 0 : 1); quit(); });
            return;
        }
        if (args.size() == 2 && (args[0] == "--capture" || args[0] == "--verify-ui" || args[0] == "--verify-device" ||
                                 args[0] == "--verify-native" || args[0] == "--verify-held-keys" || args[0] == "--verify-production-device" ||
                                 args[0] == "--verify-production-ui" || args[0] == "--verify-rack-ui" ||
                                 args[0] == "--verify-instrument-ui" || args[0] == "--verify-effect-ui")) {
            auto isolated = std::make_unique<kj::ui::Workspace>(devices, nullptr, args[0] == "--verify-production-ui" || args[0] == "--verify-rack-ui");
            isolated->set_device_panels(panels);
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1]);
            if (args[0] == "--verify-native") {
                setApplicationReturnValue(isolated->verify_native(directory));
                quit();
                return;
            }
            if (args[0] == "--verify-held-keys") {
                setApplicationReturnValue(isolated->verify_held_keys(directory));
                quit();
                return;
            }
            if (args[0] == "--verify-device") {
                setApplicationReturnValue(isolated->verify_device(directory));
                quit();
                return;
            }
            if (args[0] == "--verify-production-device") {
                setApplicationReturnValue(isolated->verify_production_device(directory));
                quit();
                return;
            }
            const auto ok = args[0] == "--verify-instrument-ui" ? isolated->verify_instrument(directory) :
                args[0] == "--verify-effect-ui" ? isolated->verify_effect_panel(directory) :
                args[0] == "--verify-rack-ui" ? isolated->verify_channel_rack(directory) :
                args[0] == "--capture" ? isolated->capture(directory) :
                args[0] == "--verify-production-ui" ? isolated->verify_production(directory) : isolated->verify(directory);
            setApplicationReturnValue(ok ? 0 : 1);
            quit();
            return;
        }
#endif
        splash = std::make_unique<kj::ui::Splash>(getApplicationVersion());
        splash->show([this, args] { start(args); });
    }

    // Builds the workspace once the splash is on screen.
    void start(const juce::StringArray& args) {
        juce::PropertiesFile::Options options;
        options.applicationName = "KJ Desktop";
        options.filenameSuffix = "settings";
        options.folderName = "KJ Desktop";
        options.osxLibrarySubFolder = "Application Support";
        properties.setStorageParameters(options);
        window = std::make_unique<Window>(devices, properties.getUserSettings());
        window->workspace().set_device_panels(panels);
        window->workspace().set_autosave(kj::default_autosave_folder());
        window->workspace().set_recordings(kj::default_recordings_folder());
        start_samples();
#if defined(KJ_VST3_HOST) || defined(KJ_CLAP_HOST)
#ifdef KJ_VST3_HOST
        external = std::make_unique<kj::vst3::Host>(devices, [this](std::string_view type) { window->workspace().refresh_devices(type); });
#endif
#ifdef KJ_CLAP_HOST
        clap_external = std::make_unique<kj::clap::Host>(devices, [this](std::string_view type) { window->workspace().refresh_devices(type); });
#endif
        kj::ui::Workspace::PluginHost plugins;
        plugins.offers.list = [this] {
            std::vector<kj::ui::DeviceOffer> offers;
#ifdef KJ_VST3_HOST
            for (const auto& entry : external->offers())
                offers.push_back({entry.type, entry.description.name.toStdString(),
                                  entry.description.manufacturerName.toStdString(), entry.description.isInstrument,
                                  entry.fingerprint, "VST3"});
#endif
#ifdef KJ_CLAP_HOST
            for (const auto& entry : clap_external->offers())
                offers.push_back({entry.type, entry.name, entry.publisher, entry.instrument, entry.fingerprint, "CLAP"});
#endif
            return offers;
        };
        plugins.offers.begin = [this](const std::string& type) {
#ifdef KJ_CLAP_HOST
            if (type.starts_with("clap.")) {
                auto load = clap_external->begin(type);
                return kj::ui::DeviceLoad{std::move(load.work), std::move(load.finish)};
            }
#endif
#ifdef KJ_VST3_HOST
            auto load = external->begin(type);
            return kj::ui::DeviceLoad{std::move(load.work), std::move(load.finish)};
#else
            throw kj::Error(kj::ErrorCode::missing, "No plug-in host offers this type");
#endif
        };
        plugins.offers.prepare = [this](const std::string& type) {
#ifdef KJ_CLAP_HOST
            if (type.starts_with("clap.")) { clap_external->prepare(type); return; }
#endif
#ifdef KJ_VST3_HOST
            external->prepare(type);
#else
            throw kj::Error(kj::ErrorCode::missing, "No plug-in host offers this type");
#endif
        };
        plugins.rescan = [this] {
#ifdef KJ_VST3_HOST
            external->rescan();
#endif
#ifdef KJ_CLAP_HOST
            clap_external->rescan();
#endif
        };
        plugins.folders.list = [this] {
            std::vector<kj::ui::SearchedFolder> folders;
            const auto add = [&](const std::vector<kj::hosting::SearchedFolder>& list) {
                for (const auto& folder : list) {
                    using From = kj::hosting::SearchedFolder::State;
                    using To = kj::ui::SearchedFolder::State;
                    const auto state = folder.state == From::found ? To::found : folder.state == From::missing ? To::missing :
                                       folder.state == From::incomplete ? To::incomplete : To::waiting;
                    const auto existing = std::ranges::find(folders, folder.path, &kj::ui::SearchedFolder::path);
                    if (existing == folders.end()) {
                        folders.push_back({folder.path, folder.problem, folder.standard, state, folder.plugins});
                    } else {
                        existing->items += folder.plugins;
                        existing->standard = existing->standard || folder.standard;
                        if (state != To::found && (existing->state == To::found || state == To::incomplete)) existing->state = state;
                        if (folder.problem.isNotEmpty())
                            existing->problem = existing->problem.isEmpty() ? folder.problem : existing->problem + "; " + folder.problem;
                    }
                }
            };
#ifdef KJ_VST3_HOST
            add(external->folders());
#endif
#ifdef KJ_CLAP_HOST
            add(clap_external->folders());
#endif
            return folders;
        };
        plugins.folders.progress = [this] {
            juce::String text;
#ifdef KJ_VST3_HOST
            text = external->progress();
#endif
#ifdef KJ_CLAP_HOST
            const auto clap = clap_external->progress();
            if (clap.isNotEmpty()) text = text.isNotEmpty() ? text + " / " + clap : clap;
#endif
            return text;
        };
        const auto knows_folder = [](const auto& host, const juce::String& path, bool custom_only) {
            for (const auto& folder : host->folders())
                if (folder.path == path && (!custom_only || !folder.standard)) return true;
            return false;
        };
        plugins.folders.add = [this, knows_folder](const juce::File& folder) {
            bool added = false;
#ifdef KJ_VST3_HOST
            if (!knows_folder(external, folder.getFullPathName(), false)) { external->add_folder(folder); added = true; }
#endif
#ifdef KJ_CLAP_HOST
            if (!knows_folder(clap_external, folder.getFullPathName(), false)) { clap_external->add_folder(folder); added = true; }
#endif
            if (!added) throw kj::Error(kj::ErrorCode::conflict, "KJ already searches this folder");
        };
        plugins.folders.change = [this, knows_folder](const juce::String& path, const juce::File& to) {
            bool changed = false;
#ifdef KJ_VST3_HOST
            if (knows_folder(external, path, true)) { external->change_folder(path, to); changed = true; }
#endif
#ifdef KJ_CLAP_HOST
            if (knows_folder(clap_external, path, true)) { clap_external->change_folder(path, to); changed = true; }
#endif
            if (!changed) throw kj::Error(kj::ErrorCode::missing, "This folder is no longer in the list");
        };
        plugins.folders.remove = [this, knows_folder](const juce::String& path) {
            bool removed = false;
#ifdef KJ_VST3_HOST
            if (knows_folder(external, path, true)) { external->remove_folder(path); removed = true; }
#endif
#ifdef KJ_CLAP_HOST
            if (knows_folder(clap_external, path, true)) { clap_external->remove_folder(path); removed = true; }
#endif
            if (!removed) throw kj::Error(kj::ErrorCode::missing, "This folder is no longer in the list");
        };
        plugins.show_report = [this] {
            juce::String report;
#ifdef KJ_VST3_HOST
            report = external->report();
#endif
#ifdef KJ_CLAP_HOST
            report = report.isEmpty() ? clap_external->report() : report + "\n\n" + clap_external->report();
#endif
            juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::InfoIcon)
                .withTitle("Plug-in Scan Report").withMessage(report).withButton("Close")
                .withAssociatedComponent(&window->workspace()), nullptr);
        };
        window->workspace().set_plugin_host(std::move(plugins));
        window->workspace().set_device_editor([this](auto* provider) {
#ifdef KJ_VST3_HOST
            if (external->has_editor(provider)) return true;
#endif
#ifdef KJ_CLAP_HOST
            if (clap_external->has_editor(provider)) return true;
#endif
            return false;
        }, [this](const auto& state, auto commit, auto audition, auto report) {
#ifdef KJ_CLAP_HOST
            if (state.type.starts_with("clap."))
                return clap_external->open_editor(state, window->getWindowHandle(), std::move(commit), std::move(audition), std::move(report));
#endif
#ifdef KJ_VST3_HOST
            return external->open_editor(state, window->getWindowHandle(), std::move(commit), std::move(audition), std::move(report));
#else
            throw kj::Error(kj::ErrorCode::missing, "Original plug-in editor is unavailable");
#endif
        });
#endif
        // Discovery needs no approval: changed modules are scanned in a constrained process, and a plug-in loads
        // when first chosen or when the open project needs it.
#ifdef KJ_VST3_HOST
        external->start_library([this](juce::String text, bool error) { window->workspace().plugin_status(std::move(text), error); },
                                [this] { window->workspace().plugins_changed(); });
#endif
#ifdef KJ_CLAP_HOST
        clap_external->start_library([this](juce::String text, bool error) { window->workspace().plugin_status(std::move(text), error); },
                                     [this] { window->workspace().plugins_changed(); });
#endif
        // An unknown or retired option, such as --demo in an old shortcut, opens an empty project.
        kj::ui::Workspace::Startup steps{[this](const kj::ui::LoadStep& step) { if (splash) splash->set(step); }, [this] { finish_start(); }};
        if (args.size() == 1 && !args[0].startsWith("--"))
            window->workspace().open(juce::File::getCurrentWorkingDirectory().getChildFile(args[0]), std::move(steps));
        else window->workspace().open_at_start(std::move(steps));
    }
    // ADR-115: the sound library reads its folders on its own thread, beside the plug-in scan.
    void start_samples() {
        auto& library = kj::application_sample_library();
        library.use_formats({kj::ui::audio_import::inspect, kj::ui::audio_import::convert});
        const auto path = [](const juce::String& text) { return std::filesystem::path(text.toWideCharPointer()); };
        kj::ui::Workspace::SampleHost host;
        host.folders.list = [&library] {
            std::vector<kj::ui::SearchedFolder> folders;
            for (const auto& folder : library.folders()) {
                juce::StringArray unreadable;
                for (const auto& name : folder.unreadable) unreadable.add(juce::String::fromUTF8(name.c_str()));
                using From = kj::LibraryFolder::State;
                using To = kj::ui::SearchedFolder::State;
                folders.push_back({juce::String(folder.path.wstring().c_str()), juce::String::fromUTF8(folder.problem.c_str()), folder.own,
                                   folder.state == From::found ? To::found : folder.state == From::missing ? To::missing :
                                   folder.state == From::incomplete ? To::incomplete : To::waiting, static_cast<int>(folder.sounds), std::move(unreadable)});
            }
            return folders;
        };
        host.folders.progress = [&library] {
            const auto scan = library.progress();
            return scan.running ? "Reading sounds: " + juce::String(static_cast<juce::int64>(scan.read)) + " new or changed" : juce::String();
        };
        host.folders.background = [&library] {
            const auto work = library.progress();
            return work.analyzing ? "Finding the tags of " + juce::String(static_cast<juce::int64>(work.waiting + 1)) + " sounds" : juce::String();
        };
        host.folders.add = [&library, path](const juce::File& folder) {
            library.add_folder(path(folder.getFullPathName()));
            library.start_scan();
        };
        host.folders.change = [&library, path](const juce::String& from, const juce::File& to) {
            library.change_folder(path(from), path(to.getFullPathName()));
            library.start_scan();
        };
        host.folders.remove = [&library, path](const juce::String& folder) { library.remove_folder(path(folder)); };
        host.rescan = [&library] { library.start_scan(); };
        host.open_own = [&library] {
            const juce::File folder(juce::String(library.own_folder().wstring().c_str()));
            if (folder.createDirectory().wasOk()) folder.startAsProcess();
        };
        host.library = &library;
        window->workspace().set_sample_host(std::move(host));
        library.start_scan();
    }
    void finish_start() {
        window->present();
        splash.reset();
        window->workspace().start_live(); // After the first project is open, because another one ends the connections.
    }

    void shutdown() override {
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        async_verification.reset();
#endif
#ifdef KJ_ENABLE_LIVE_VERIFICATION
        timeline_verification.reset();
#endif
        splash.reset();
        if (window) kj::application_sample_library().stop();
        window.reset();
#ifdef KJ_VST3_HOST
        external.reset();
#endif
#ifdef KJ_CLAP_HOST
        clap_external.reset();
#endif
        properties.saveIfNeeded();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    }
    void systemRequestedQuit() override { if (window) window->close(); else quit(); }

private:
    kj::ui::SecondaryAlerts<> secondary_alerts;
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    std::unique_ptr<kj::ui::Workspace> async_verification;
#endif
    kj::DeviceCatalog devices = [] {
        auto catalog = kj::make_application_devices();
        catalog.use_presets(std::make_shared<kj::PresetLibrary>(kj::default_preset_folder()));
        return catalog;
    }();
    kj::ui::DevicePanels panels = kj::make_application_panels();
#ifdef KJ_VST3_HOST
    std::unique_ptr<kj::vst3::Host> external;
#endif
#ifdef KJ_CLAP_HOST
    std::unique_ptr<kj::clap::Host> clap_external;
#endif
    juce::ApplicationProperties properties;
    std::unique_ptr<Window> window;
    std::unique_ptr<kj::ui::Splash> splash;
#ifdef KJ_ENABLE_LIVE_VERIFICATION
    std::unique_ptr<kj::ui::Workspace> timeline_verification;
#endif
};
} // namespace

START_JUCE_APPLICATION(KJApplication)
