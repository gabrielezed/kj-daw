#pragma once

#include "WorkspaceState.hpp"

#include <kj/autosave.hpp>

#include <chrono>
#include <future>

namespace kj::ui {

// PERSIST-002: keeps recovery copies of the open project while it has unsaved changes. The message thread only takes
// the immutable project. Writing and removing run on one worker, so a slow disk never holds the interface, the audio
// or an agent. It changes neither the project, its revision, its history nor the unsaved mark.
class Autosaver {
public:
    using Clock = std::chrono::steady_clock;

    explicit Autosaver(std::filesystem::path folder) : root(std::move(folder)) {}
    // Ends without removing the copies, as a crash would.
    ~Autosaver() {
        stop.request_stop();
        if (task.valid()) task.wait();
    }
    Autosaver(const Autosaver&) = delete;
    Autosaver& operator=(const Autosaver&) = delete;

    const std::filesystem::path& folder() const { return root; }
    bool busy() const { return task.valid(); }

    // Zero switches autosave off. The copies that exist stay until the project is saved or closed.
    void set_interval(std::chrono::milliseconds value) { interval = value; }

    // Called often. A copy is written one interval after the first change that the last copy does not have.
    void tick(const WorkspaceState& state, Clock::time_point now = Clock::now()) {
        if (!settle(now)) return;
        observe(state);
        if (!dirty) {
            changed.reset();
            if (store) retire();
            return;
        }
        if (interval.count() <= 0 || seen == written) { changed.reset(); return; }
        if (!changed) changed = now;
        if (now - *changed >= interval) write(state);
    }

    // Writes a copy now, for example before a plug-in loads for the first time.
    void protect(const WorkspaceState& state, Clock::time_point now = Clock::now()) {
        if (!settle(now)) return;
        observe(state);
        if (dirty && interval.count() > 0 && seen != written) write(state);
    }

    // Continues with the copies that the project was just recovered from. They stay until it is saved or closed.
    void adopt(AutosaveSession recovered, const WorkspaceState& state) {
        finish();
        if (store) drop();
        store = std::make_shared<Store>(std::move(recovered));
        baseline = state.baseline;
        seen = {};
        observe(state);
        written = seen;
        changed.reset();
    }

    // The musician saved the project or chose to close it without saving. Nothing is written afterwards.
    void close() {
        stop.request_stop();
        finish();
        if (store) drop();
        interval = {};
    }

    // The first failure since the last copy that worked, once, or null.
    std::exception_ptr take_error() { return std::exchange(error, nullptr); }

private:
    using Store = std::optional<AutosaveSession>; // Empty until the worker has made the folder.

    // Collects a finished job. False while one is running.
    bool settle(Clock::time_point now) {
        if (!task.valid()) return true;
        if (task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        try {
            task.get();
            if (writing) failing = false;
        } catch (const std::exception&) {
            if (writing) {
                written.reset();
                changed = now; // Tries again after another interval.
            }
            if (!std::exchange(failing, true)) error = std::current_exception();
        }
        return true;
    }

    void observe(const WorkspaceState& state) {
        if (baseline != state.baseline) {
            baseline = state.baseline;
            seen.reset();
            written.reset();
            changed.reset();
            if (store) retire();
        }
        if (seen == state.present().project) return;
        seen = state.present().project;
        dirty = state.dirty(); // Compares whole projects, so only after a change.
    }

    void write(const WorkspaceState& state) {
        if (busy()) return; // Older copies are being removed. The next call writes.
        AutosaveSource source{state.display_name(), state.path, !state.read_only()};
        written = seen;
        changed.reset();
        if (!store) store = std::make_shared<Store>();
        writing = true;
        task = std::async(std::launch::async,
            [store = store, folder = root, project = seen, source = std::move(source), token = stop.get_token()] {
                auto& session = *store;
                std::error_code unreadable; // Someone may have emptied the folder while KJ was running.
                if (session && !std::filesystem::is_directory(folder / session->id(), unreadable)) session.reset();
                if (!session) session = AutosaveSession::create(folder);
                session->write(*project, source, token);
            });
    }

    void retire() {
        writing = false;
        task = std::async(std::launch::async, [store = std::exchange(store, {})] { if (*store) (*store)->discard(); });
    }

    void finish() {
        if (!task.valid()) return;
        try { task.get(); } catch (const std::exception&) {} // The document is already saved or given up.
    }
    void drop() {
        const auto old = std::exchange(store, {});
        try { if (*old) (*old)->discard(); }
        catch (const std::exception&) { error = std::current_exception(); }
    }

    std::filesystem::path root;
    std::chrono::milliseconds interval{};
    std::uint64_t baseline{};
    std::shared_ptr<const Project> seen, written; // The last project looked at, and the one in the newest copy.
    std::optional<Clock::time_point> changed;
    std::shared_ptr<Store> store; // The copies of the open document. Only the worker uses them while it runs.
    std::exception_ptr error;
    std::stop_source stop;
    bool dirty{}, writing{}, failing{};
    std::future<void> task;
};

} // namespace kj::ui
