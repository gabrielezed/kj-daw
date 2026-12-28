// Opening a project: reading and plug-in loading run on workers, and only the finished parts reach the message thread.
#include "Workspace.hpp"
#include "../core/Paths.hpp"

namespace kj::ui {

struct Workspace::Document {
    std::filesystem::path path;
    std::shared_ptr<ProjectStorage> owner;
    ProjectRecovery content;
    std::optional<ProjectStorage::UndoEntries> undo;
    std::optional<Project> read_only; // The saved project when KJ cannot own the file.
    juce::String reason, error;
    bool older{}, undo_lost{};

    bool asks() const { return error.isEmpty() && (read_only || content.candidate); }
};

struct Workspace::PluginBatch {
    struct Item { DeviceOffer offer; DeviceLoad load; };
    std::vector<Item> items;
};

// Runs on any thread. `owner` is the writer that already holds the file, if any.
Workspace::Document Workspace::read_document(const std::filesystem::path& path, std::shared_ptr<ProjectStorage> owner) {
    Document result;
    result.path = path;
    try {
        result.owner = owner ? std::move(owner) : std::make_shared<ProjectStorage>(path);
        result.content = result.owner->open();
        if (result.content.candidate) return result;
        if (!result.content.saved) throw Error(ErrorCode::missing, "The project file does not exist.");
        result.older = result.content.saved_format < project_format_version;
        if (!result.older) {
            try { result.undo = result.owner->load_undo(); }
            catch (const std::exception&) { result.undo_lost = true; }
        }
    } catch (const Error& e) {
        result.error = error_text(e);
        if (e.code != ErrorCode::conflict && e.code != ErrorCode::format && e.code != ErrorCode::io) return result;
        try {
            result.read_only = load_project(path);
            result.reason = e.code == ErrorCode::conflict
                ? "This file is open for saving elsewhere or has changed on disk."
                : "KJ could not verify recovery or open this file for saving. Existing files were kept.";
            result.error.clear();
        } catch (const std::exception&) {
            // Keep the original error when there is no readable saved project.
        }
    } catch (const std::exception& e) { result.error = error_text(e); }
    return result;
}

// Shows a document that was read, or the question it raises. Returns false after reporting an error.
bool Workspace::present(Document document) {
    try {
        if (document.error.isNotEmpty()) { report(document.error); return false; }
        if (document.read_only) {
            show_read_only(document.path, std::move(*document.read_only), document.reason);
            return true;
        }
        if (document.content.candidate) {
            show_recovery(std::move(document.owner), document.content.saved.has_value());
            return true;
        }
        state.replace(std::move(*document.content.saved), document.owner->path(), document.owner);
        if (document.undo) {
            try { state.restore_history(*document.undo); }
            catch (const std::exception&) { document.undo_lost = true; }
        }
        if (document.content.interrupted) report("An incomplete save was set aside. The last saved version is open.", false);
        else if (document.undo_lost) report("The saved undo history could not be read. The project opened without it.", false);
        else if (document.older) report("Opened an older project  /  The first save keeps a copy of the original file", false);
        else report("Opened  /  " + juce_path(document.path).getFileName(), false);
        return true;
    } catch (const std::exception& e) { report(error_text(e)); return false; }
}

bool Workspace::load(const juce::File& file, bool as_copy) {
    const auto path = file_path(file);
    if (!as_copy) return present(read_document(path, state.refers_to(path) ? state.writer() : nullptr));
    try {
        state.replace(load_project(path));
        report("Project copy  /  Save As to keep your changes", false);
        return true;
    } catch (const std::exception& e) { report(error_text(e)); return false; }
}

void Workspace::open(const juce::File& file, Startup view) {
    if (state.opening) return;
    startup = std::move(view);
    reading_document = true;
    begin_opening({"Opening " + file.getFileName()});
    const auto path = file_path(file);
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    open_job = std::jthread([guard, path, owner = state.refers_to(path) ? state.writer() : nullptr] {
        const auto document = std::make_shared<Document>(read_document(path, owner));
        juce::MessageManager::callAsync([guard, document] { if (guard) guard->opened(std::move(*document)); });
    });
}

void Workspace::open_at_start(Startup view) {
    const auto path = opens_last() && !recent.projects().isEmpty() ? recent.projects()[0] : juce::String();
    if (path.isEmpty()) { view.ready(); return; }
    const juce::File file(path);
    if (!file.existsAsFile()) {
        view.ready();
        open_recent(0); // Says that the file is gone and offers to forget it.
        return;
    }
    // The mark stays when KJ ends while it opens the project, so that a broken one cannot stop every start.
    const auto begin = [this, file, path](Startup steps) {
        preferences->setValue("openingAtStart", path);
        preferences->saveIfNeeded();
        steps.ready = [this, ready = std::move(steps.ready)] {
            preferences->removeValue("openingAtStart");
            preferences->saveIfNeeded();
            if (ready) ready();
        };
        open(file, std::move(steps));
    };
    if (preferences->getValue("openingAtStart") != path) { begin(std::move(view)); return; }
    preferences->removeValue("openingAtStart");
    view.ready();
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon)
        .withTitle("Open " + file.getFileName() + " again?")
        .withMessage("KJ closed while it was opening this project at the last start, so it started with a new one.")
        .withButton("Open").withButton("New Project").withAssociatedComponent(this),
        [guard, begin](int button) { if (guard && button == 1) guard->request_close([begin] { begin({}); }); });
}

void Workspace::opened(Document document) {
    reading_document = false;
    if (close_after_export) return;
    const auto name = juce_path(document.path).getFileName();
    // A question needs the main window, without the splash or the progress panel in front of it.
    const bool asks = document.asks();
    if (asks) end_opening();
    const bool shown = present(std::move(document));
    if (asks) return;
    if (shown) {
        load_project_plugins(true);
        return;
    }
    const auto error = message;
    end_opening();
    // The status line alone could be replaced by a plug-in scan before anyone reads it.
    juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon)
        .withTitle("Could not open " + name).withMessage(error).withButton("Close").withAssociatedComponent(this), nullptr);
}

// PERSIST-002: unsaved work and the project file it belongs to.
struct Workspace::RecoveredDocument {
    std::optional<AutosaveSession> session;
    std::optional<AutosaveSession::Recovered> content;
    std::optional<Document> file;
    juce::String error;
};

void Workspace::open_unsaved_work(const AutosaveInfo& copy) {
    if (state.opening || !autosaver) return;
    request_close([this, copy] {
        if (state.opening) return;
        reading_document = true;
        begin_opening({"Recovering " + RecoveryPanel::label(copy)});
        const auto guard = juce::Component::SafePointer<Workspace>(this);
        open_job = std::jthread([guard, copy, folder = autosaver->folder(),
                                 owner = state.refers_to(copy.source.project) ? state.writer() : nullptr] {
            const auto result = std::make_shared<RecoveredDocument>();
            try {
                result->session = AutosaveSession::open(folder, copy.id);
                result->content = result->session->load();
                const auto& source = result->content->info.source;
                if (!source.project.empty() && source.writable) result->file = read_document(source.project, owner);
            } catch (const std::exception& e) { result->error = error_text(e); }
            juce::MessageManager::callAsync([guard, result] { if (guard) guard->recovered(std::move(*result)); });
        });
    });
}

// The recovered work opens as unsaved changes to its file. Without a file that KJ can write, it opens as a new project.
void Workspace::recovered(RecoveredDocument document) {
    reading_document = false;
    if (close_after_export) return;
    try {
        if (document.error.isNotEmpty()) throw Error(ErrorCode::io, document.error.toStdString());
        auto& file = document.file;
        const bool attached = file && file->error.isEmpty() && !file->asks() && file->content.saved;
        if (attached) state.replace(std::move(*file->content.saved), file->owner->path(), file->owner);
        else state.replace(Project{"Untitled", 120'000, 1, {}});
        state.restore_version(std::move(document.content->project));
        autosaver->adopt(std::move(*document.session), state);
        report("Recovered unsaved work from " + RecoveryPanel::when(document.content->info) +
               (attached ? "  /  Save to keep it" : "  /  Save As to keep it"), false);
        load_project_plugins(true);
    } catch (const std::exception& e) {
        end_opening();
        juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle("Could not recover this work").withMessage(error_text(e)).withButton("Close").withAssociatedComponent(this), nullptr);
    }
}

void Workspace::begin_opening(const LoadStep& step) {
    state.opening = true;
    show_step(step);
}

void Workspace::show_step(const LoadStep& step) {
    if (startup.step) { startup.step(step); return; }
    if (!state.opening) { report(step.text, false); return; }
    if (!opening_panel) {
        opening_panel = std::make_unique<OpeningPanel>(theme.colors);
        opening_panel->setBounds(getLocalBounds());
        addAndMakeVisible(*opening_panel);
        if (isShowing()) opening_panel->enterModalState(true);
    }
    opening_panel->set(step);
}

void Workspace::end_opening() {
    state.opening = false;
    if (opening_panel) {
        opening_panel->exitModalState(0);
        opening_panel.reset();
        if (isShowing()) grabKeyboardFocus();
    }
    if (const auto ready = std::exchange(startup, {}).ready) ready();
}

void Workspace::rescan_project_plugins() {
    plugin_failures.clear();
    if (plugin_host.rescan) plugin_host.rescan();
}

void Workspace::plugins_changed() {
    plugins_scanned = true;
    load_project_plugins(false);
    if (chain_panel.isVisible()) fx_chain.refresh();
    instrument_editor.refresh();
}

std::vector<std::pair<std::string, juce::String>> Workspace::unloaded_devices() const {
    std::vector<std::pair<std::string, juce::String>> result;
    const auto add = [&](const std::string& type, const juce::String& place) {
        if (type.empty() || type == audio_only_type || DeviceOffers::loaded(state.devices, type) ||
            state.devices.effect(type)) return;
        const auto known = std::ranges::find(result, type, &std::pair<std::string, juce::String>::first);
        if (known == result.end()) result.emplace_back(type, place);
        else known->second << ", " << place;
    };
    const auto chain = [&](const std::vector<Insert>& inserts, const juce::String& channel) {
        for (const auto& slot : inserts) add(slot.type, "effect on " + channel);
    };
    const auto& project = *state.view.project;
    for (const auto& track : project.tracks) {
        const auto name = juce::String::fromUTF8(track.name.c_str());
        add(track.instrument.type, "instrument on " + name);
        chain(track.inserts, name);
    }
    for (const auto& group : project.groups) chain(group.inserts, juce::String::fromUTF8(group.name.c_str()));
    chain(project.master_inserts, "Master");
    return result;
}

// Offered plug-ins that the open project uses load without asking. Missing ones keep their saved state.
// `opening` keeps the project out of reach until they are ready. A scan that ends later loads in the background.
void Workspace::load_project_plugins(bool opening) {
    plugins_generation = state.generation;
    auto batch = std::make_shared<PluginBatch>();
    if (state.offers.list && state.offers.begin) {
        const auto offers = state.offers.list();
        for (const auto& [type, place] : unloaded_devices()) {
            const auto offer = std::ranges::find(offers, type, &DeviceOffer::type);
            if (offer == offers.end()) continue;
            // A plug-in that failed is tried again only when its binary changed or the user asked for a scan.
            const auto failed = plugin_failures.find(type);
            if (failed == plugin_failures.end() || failed->second.first != offer->fingerprint) batch->items.push_back({*offer, {}});
        }
    }
    if (opening && !batch->items.empty() && !state.opening) begin_opening({"Loading plug-ins"});
    if (plugins_loading) {
        plugins_again = true;
        return;
    }
    if (batch->items.empty()) {
        report_plugins();
        if (state.opening && !reading_document) end_opening();
        return;
    }
    for (auto& item : batch->items) {
        try { item.load = state.offers.begin(item.offer.type); }
        catch (const std::exception& e) { plugin_failures[item.offer.type] = {item.offer.fingerprint, error_text(e)}; }
    }
    plugins_loading = true;
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    plugin_job = std::jthread([guard, batch](std::stop_token stop) {
        const auto total = static_cast<int>(batch->items.size());
        for (int i = 0; i < total && !stop.stop_requested(); ++i) {
            const auto& item = batch->items[static_cast<std::size_t>(i)];
            LoadStep step{"Loading plug-ins " + juce::String(i + 1) + " of " + juce::String(total) + "  /  " +
                          juce::String::fromUTF8(item.offer.name.c_str()), i, total};
            juce::MessageManager::callAsync([guard, step] {
                if (guard && !guard->close_after_export) guard->show_step(step);
            });
            if (item.load.work) item.load.work();
        }
        juce::MessageManager::callAsync([guard, batch] { if (guard) guard->plugins_loaded(*batch); });
    });
}

void Workspace::plugins_loaded(PluginBatch& batch) {
    plugins_loading = false;
    if (close_after_export) return;
    // Publish them together: each new device invalidates the prepared playback.
    for (auto& item : batch.items) {
        if (!item.load.finish) continue;
        try { item.load.finish(); plugin_failures.erase(item.offer.type); }
        catch (const std::exception& e) { plugin_failures[item.offer.type] = {item.offer.fingerprint, error_text(e)}; }
    }
    if (std::exchange(plugins_again, false)) {
        // Another project or another scan arrived meanwhile.
        load_project_plugins(state.opening);
        return;
    }
    report_plugins();
    if (state.opening && !reading_document) end_opening();
    if (chain_panel.isVisible()) fx_chain.refresh();
    instrument_editor.refresh();
}

void Workspace::report_plugins() {
    if (!state.offers.list) return;
    juce::StringArray failed, missing;
    for (const auto& [type, place] : unloaded_devices()) {
        if (const auto failure = plugin_failures.find(type); failure != plugin_failures.end()) failed.add(failure->second.second);
        else if (plugins_scanned) missing.add(place);
    }
    juce::StringArray lines;
    if (!failed.isEmpty()) lines.add("Some plug-ins in this project could not load: " + failed.joinIntoString("; "));
    if (!missing.isEmpty()) lines.add("Plug-ins not found on this computer: " + missing.joinIntoString("; "));
    if (!lines.isEmpty()) report(lines.joinIntoString("  /  "), true);
}

} // namespace kj::ui
