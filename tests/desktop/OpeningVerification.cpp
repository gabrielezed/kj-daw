// Opening a project: the message thread keeps running, nothing can use the project before it is ready, plug-ins that
// fail or are missing are named, and questions appear without the splash in front of them. Unsaved work of an earlier
// process opens without touching its file.
#include "workspace/Workspace.hpp"
#include "core/Paths.hpp"

#include <thread>

namespace kj::ui {
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool image(juce::Component& view, const juce::File& destination) {
    destination.deleteFile();
    const auto stream = destination.createOutputStream();
    const auto bitmap = view.createComponentSnapshot(view.getLocalBounds(), true, 2.0f);
    return stream && bitmap.isValid() && juce::PNGImageFormat().writeImageToStream(bitmap, *stream);
}
} // namespace

struct Workspace::OpeningCase final : private juce::Timer {
    OpeningCase(Workspace& owner, DeviceCatalog& devices, const juce::File& directory, std::function<void(bool)> finished)
        : host(owner), catalog(devices), folder(directory), done(std::move(finished)) {
        if (host.guarded([&] { prepare(); }, folder)) startTimer(10);
        else finish(false);
    }

private:
    Workspace& host;
    DeviceCatalog& catalog;
    juce::File folder;
    std::function<void(bool)> done;
    juce::StringArray steps;
    std::shared_ptr<std::atomic<int>> attempts = std::make_shared<std::atomic<int>>(0);
    std::unique_ptr<ProjectStorage> writer;
    int phase{}, ticks{}, loading_ticks{};
    bool ready{}, captured{};
    juce::File copies{folder.getChildFile("Autosave")}, work{folder.getChildFile("Work.kj")};
    juce::String before;
    AutosaveInfo never_saved;
    std::unique_ptr<juce::PropertiesFile> preferences;
    std::unique_ptr<Workspace> next; // KJ after a restart.

    Startup observer() {
        ready = false;
        return {[this](const LoadStep& step) { steps.addIfNotAlreadyThere(step.text); },
                [this] {
                    require(!host.state.opening, "The window appeared before opening finished");
                    ready = true;
                }};
    }

    void prepare() {
        require(folder.createDirectory().wasOk(), "Cannot create the verification folder");
        host.setSize(1280, 800);
        Splash splash("0.0.0");
        splash.set({"Loading plug-ins 3 of 8  /  Example Synth", 2, 8});
        require(image(splash, folder.getChildFile("splash.png")), "Splash capture failed");

        auto project = load_project(file_path(juce::File(juce::String::fromUTF8(KJ_TEST_FIXTURES)).getChildFile("evening-desktop.kj")));
        require(project.tracks.size() >= 3, "The fixture needs three tracks");
        project.tracks[0].instrument = DeviceState{"test.slow", 1};
        project.tracks[1].instrument = DeviceState{"test.broken", 1};
        project.tracks[2].instrument = DeviceState{"test.absent", 1};
        const auto file = folder.getChildFile("plugins.kj");
        folder.getChildFile("plugins.kj.kj-recovery").deleteRecursively();
        file.deleteFile();
        ProjectStorage(file_path(file)).save(project);

        host.state.offers.list = [] {
            return std::vector<DeviceOffer>{{"test.slow", "Slow Synth", "KJ", true, "1"}, {"test.broken", "Broken Synth", "KJ", true, "1"}};
        };
        host.state.offers.begin = [this](const std::string& type) -> DeviceLoad {
            const bool works = type == "test.slow";
            return {[count = attempts, works] {
                        if (!works) ++*count;
                        std::this_thread::sleep_for(std::chrono::milliseconds(400));
                    },
                    [this, works] {
                        if (!works) throw Error(ErrorCode::invalid, "Broken Synth: Citt\xc3\xa0 did not start");
                        auto provider = std::make_shared<InstrumentProvider>(*catalog.instruments().front());
                        provider->id = "test.slow";
                        catalog.admit(std::move(provider));
                    }};
        };
        const auto before = host.state.view.project;
        host.open(file, observer());
        require(host.state.opening && host.state.view.project == before, "Opening blocked the caller");
        host.dispatch(select_all);
        require(host.keyPressed(juce::KeyPress('n')) && !host.isInterestedInFileDrag({"demo.wav"}), "Input reached an opening project");
    }

    void advance() {
        if (++ticks >= 1500) throw std::runtime_error("Opening did not complete in phase " + std::to_string(phase));
        if (host.state.opening && host.plugins_loading) ++loading_ticks;
        const auto* dialog = juce::Component::getCurrentlyModalComponent();
        if (phase == 0) {
            if (!ready) return;
            require(loading_ticks >= 10, "The message thread stopped while plug-ins were loading");
            require(steps.contains("Opening plugins.kj") && steps.contains("Loading plug-ins 1 of 2  /  Slow Synth") &&
                    steps.contains("Loading plug-ins 2 of 2  /  Broken Synth"), "The steps were not named");
            require(host.state.view.project->tracks[0].instrument.type == "test.slow" && catalog.find("test.slow"),
                    "The project was shown before its plug-in was ready");
            require(host.warning && host.message.contains(juce::String::fromUTF8("Broken Synth: Citt\xc3\xa0")),
                    "The failed plug-in was not named, or its accented text is wrong");
            // The end of an unchanged scan names what is missing and does not repeat the failed load.
            host.plugins_changed();
            require(!host.plugins_loading && *attempts == 1, "A failed plug-in was loaded twice");
            require(host.message.contains("not found") &&
                    host.message.contains(juce::String(host.state.view.project->tracks[2].name)), "The missing plug-in was not named");
            // Opened from the File menu, the progress panel covers the workspace.
            host.plugin_failures.clear();
            host.open(folder.getChildFile("plugins.kj"));
            require(host.opening_panel != nullptr, "The progress panel is missing");
            phase = 1;
        } else if (phase == 1) {
            if (host.plugins_loading && !captured) captured = image(host, folder.getChildFile("opening-panel.png"));
            if (host.state.opening) return;
            require(captured && !host.opening_panel && *attempts == 2, "The progress panel did not follow the load");
            host.open(folder.getChildFile("absent.kj"), observer());
            phase = 2;
        } else if (phase == 2) {
            if (!ready || !dialog) return;
            require(dialog->getName().contains("absent.kj"), "The error was not shown");
            juce::ModalComponentManager::getInstance()->cancelAllModalComponents();
            // Another writer holds this project, so KJ has to ask before it opens the file read-only.
            const auto held = folder.getChildFile("held.kj");
            folder.getChildFile("held.kj.kj-recovery").deleteRecursively();
            held.deleteFile();
            writer = std::make_unique<ProjectStorage>(file_path(held));
            writer->save(*host.state.view.project);
            phase = 3;
        } else if (phase == 3) {
            if (dialog) return;
            host.open(folder.getChildFile("held.kj"), observer());
            phase = 4;
        } else if (phase == 4) {
            if (!ready || !dialog) return;
            require(dialog->getName() == "Open read-only?", "The question was not shown");
            juce::ModalComponentManager::getInstance()->cancelAllModalComponents();
            leave_unsaved_work();
            host.set_autosave(file_path(copies));
            phase = 5;
        } else if (phase == 5) {
            if (dialog || !host.recovery_found) return;
            const auto found = *std::exchange(host.recovery_found, std::nullopt);
            require(found.size() == 2 && found[0].source.project.empty() && found[1].source.name == "Work", "The unsaved work was not found");
            never_saved = found[0];
            host.show_unsaved_work(found);
            require(host.recovery_panel && host.recovery_panel->count() == 2 && host.recovery_panel->selected()->id == found[0].id,
                    "The unsaved work is not listed");
            require(image(*host.recovery_panel, folder.getChildFile("unsaved-work.png")), "Cannot capture the unsaved work");
            host.open_unsaved_work(found[1]);
            require(host.state.opening, "Recovering blocked the caller");
            phase = 6;
        } else if (phase == 6) {
            if (host.state.opening) return;
            require(host.state.refers_to(file_path(work)) && host.state.dirty() && host.state.view.project->tracks[0].name == "Unsaved" &&
                    host.message.contains("Save to keep it"), "The recovered work is not an unsaved change of its file");
            require(work.loadFileAsString() == before, "Recovering changed the project file");
            require(copies.getNumberOfChildFiles(juce::File::findDirectories) == 2, "The copy was removed before a save");
            host.save_project_to(file_path(work));
            require(!host.state.dirty() && work.loadFileAsString() != before, "The recovered work was not saved");
            phase = 7;
        } else if (phase == 7) {
            if (copies.getNumberOfChildFiles(juce::File::findDirectories) != 1) return; // The worker removes the saved one.
            host.open_unsaved_work(never_saved);
            phase = 8;
        } else if (phase == 8) {
            if (host.state.opening) return;
            require(host.state.path.empty() && host.state.dirty() && host.state.view.project->name == "Sketch" &&
                    host.message.contains("Save As"), "Work that was never saved did not open as a new project");
            host.autosaver->close(); // As when the musician closes KJ without saving.
            require(copies.getNumberOfChildFiles(juce::File::findDirectories) == 0, "Closing kept work that was given up");
            const auto settings = folder.getChildFile("start.settings");
            settings.deleteFile();
            preferences = std::make_unique<juce::PropertiesFile>(settings, juce::PropertiesFile::Options{});
            restart();
            next->recent.add(work);
            require(starts() && !next->state.opening && next->state.path.empty(), "KJ opened a project that nobody asked for");
            next->set_opens_last(true);
            restart();
            require(!starts() && next->state.opening && preferences->getValue("openingAtStart") == work.getFullPathName(),
                    "The last project did not open at the start");
            phase = 9;
        } else if (phase == 9) {
            if (!ready) return;
            require(next->state.refers_to(file_path(work)) && !next->state.dirty() && !preferences->containsKey("openingAtStart"),
                    "The last project was not ready after the start");
            // As after a KJ that ended while it was opening the project.
            restart();
            preferences->setValue("openingAtStart", work.getFullPathName());
            require(starts() && !next->state.opening, "A project that stopped the last start opened again");
            phase = 10;
        } else if (phase == 10) {
            if (!dialog) return;
            require(dialog->getName().contains("Work.kj") && !preferences->containsKey("openingAtStart"), "KJ did not ask about the project");
            juce::ModalComponentManager::getInstance()->cancelAllModalComponents();
            phase = 11;
        } else if (phase == 11) {
            if (dialog) return;
            restart();
            next->recent.add(folder.getChildFile("gone.kj"));
            require(starts() && !next->state.opening && next->state.path.empty(), "A missing project stopped the start");
            phase = 12;
        } else if (phase == 12) {
            if (!dialog) return;
            require(dialog->getName() == "Project not found", "The missing project was not named");
            juce::ModalComponentManager::getInstance()->cancelAllModalComponents();
            phase = 13;
        } else if (phase == 13) {
            if (dialog) return;
            next.reset();
            finish(true);
        }
    }
    void restart() {
        next.reset();
        next = std::make_unique<Workspace>(host.state.devices, preferences.get(), true);
    }
    // Starts KJ without a file. Returns whether the window could be used at once.
    bool starts() {
        ready = false;
        next->open_at_start({[](const LoadStep&) {}, [this] { ready = true; }});
        return ready;
    }
    // What two KJ processes leave when they end without closing their projects.
    void leave_unsaved_work() {
        for (const auto& old : {copies, work, folder.getChildFile("Work.kj.kj-recovery"), folder.getChildFile("Work.kj.kj-history")})
            old.deleteRecursively();
        auto project = *host.state.view.project;
        for (auto& track : project.tracks) track.instrument = {}; // Missing plug-ins have their own message.
        ProjectStorage(file_path(work)).save(project);
        before = work.loadFileAsString();
        project.tracks[0].name = "Unsaved";
        AutosaveSession::create(file_path(copies)).write(project, {"Work", file_path(work)});
        std::this_thread::sleep_for(std::chrono::milliseconds(5)); // The list is sorted by time.
        project.name = "Sketch";
        AutosaveSession::create(file_path(copies)).write(project, {"Sketch", {}});
    }
    void timerCallback() override {
        if (!host.guarded([&] { advance(); }, folder)) finish(false);
    }
    void finish(bool ok) {
        stopTimer();
        if (ok) folder.getChildFile("opening.txt").replaceWithText("PASS opening\n");
        juce::MessageManager::callAsync([callback = done, ok] { callback(ok); });
    }
};

bool Workspace::guarded(const std::function<void()>& check, const juce::File& folder) {
    try { check(); return true; }
    catch (const std::exception& e) {
        folder.getChildFile("opening.txt").replaceWithText("FAIL " + juce::String(e.what()) + "\n");
        std::fprintf(stderr, "FAIL opening: %s\n", e.what());
        return false;
    }
}

void Workspace::verify_opening(DeviceCatalog& catalog, const juce::File& folder, std::function<void(bool)> done) {
    opening_case = std::make_shared<OpeningCase>(*this, catalog, folder, std::move(done));
}

} // namespace kj::ui
