#include <kj/script_runs.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace kj::script {

struct ScriptRuns::Active {
    // Work that the script waits for and only the owning thread may do.
    struct Task {
        explicit Task(std::function<void()> asked) : work(std::move(asked)) {}
        std::function<void()> work;
        std::exception_ptr error;
        bool done{};
    };

    Active(const std::filesystem::path& program, const DeviceCatalog& devices, const MediaServices& media, RunRequest asked)
        : run{.id = asked.id, .owner = asked.owner, .step = asked.step, .mode = asked.request.mode, .publish = asked.publish, .base = asked.base},
          request(std::move(asked)) {
        Hooks hooks;
        hooks.admit = request.admit;
        hooks.admit_listening = request.admit_listening;
        hooks.domain = request.domain;
        hooks.progress = [this](double fraction, const std::string& text) {
            const std::scoped_lock lock(mutex);
            run.progress = fraction;
            run.progress_text = text;
        };
        if (request.prepare)
            hooks.before = [this](const Command& command) {
                if (!request.needs_preparation || request.needs_preparation(command)) ask([this, command] { request.prepare(command); });
            };
        for (const auto& [kind, read] : request.queries)
            hooks.queries[kind] = [this, &read](const ValueMap& fields) {
                const auto answer = std::make_shared<Value>();
                ask([&read, fields, answer] { *answer = read(fields); });
                return *answer;
            };
        // Last, because the worker uses everything above.
        worker = std::jthread([this, &program, &devices, &media, hooks = std::move(hooks)](std::stop_token stop) {
            stopping = stop;
            Report result;
            try {
                result = run_on_project(program, run.base, devices, media, request.request, hooks, stop);
            } catch (const Error& error) {
                result.edit = {run.base, {}};
                result.outcome.failure = Failure{.code = std::string(code_name(error.code)), .message = error.what()};
            } catch (const std::exception&) {
                result.edit = {run.base, {}};
                result.outcome.failure = Failure{.code = "script_failed", .message = "The script could not run"};
            }
            report = std::move(result);
            finished.store(true, std::memory_order_release);
        });
    }

    // Called on the worker, which waits for service(). The work owns its values, because a stop ends the wait early.
    void ask(std::function<void()> work) {
        const auto mine = std::make_shared<Task>(std::move(work));
        std::unique_lock lock(mutex);
        task = mine;
        if (!answered.wait(lock, stopping, [&] { return mine->done; }))
            throw RunAborted{{.code = "script_cancelled", .message = "The run was cancelled"}};
        if (mine->error) std::rethrow_exception(mine->error);
    }

    void answer() {
        std::shared_ptr<Task> next;
        {
            const std::scoped_lock lock(mutex);
            next.swap(task);
        }
        if (!next) return;
        // Without the lock: loading a device can show windows that ask for the state of this run.
        std::exception_ptr error;
        try { next->work(); }
        catch (...) { error = std::current_exception(); }
        {
            const std::scoped_lock lock(mutex);
            next->error = error;
            next->done = true;
        }
        answered.notify_all();
    }

    Run snapshot(Clock::time_point now) const {
        const std::scoped_lock lock(mutex);
        auto copy = run;
        copy.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - began);
        return copy;
    }

    mutable std::mutex mutex; // Guards the progress in `run` and the task.
    std::condition_variable_any answered;
    std::shared_ptr<Task> task;
    Run run;
    const RunRequest request;
    const Clock::time_point began{Clock::now()};
    Report report; // Of the worker until `finished`.
    std::atomic_bool finished{};
    std::stop_token stopping;
    std::jthread worker; // Destroyed first: that stops the script and waits for its process.
};

ScriptRuns::ScriptRuns(std::filesystem::path program, const DeviceCatalog& devices, const MediaServices& media)
    : program_(std::move(program)), devices_(devices), media_(media) {}

ScriptRuns::~ScriptRuns() = default;

void ScriptRuns::start(RunRequest request) {
    if (active_) {
        const auto run = active_->snapshot(Clock::now());
        throw RunBusy{run.step, run.elapsed};
    }
    active_ = std::make_shared<Active>(program_, devices_, media_, std::move(request));
}

void ScriptRuns::service(const Commit& commit, Clock::time_point now) {
    std::erase_if(ended_, [&](const Ended& item) { return now - item.since >= lifetime; });
    if (!active_) return;
    const auto current = active_;
    current->answer();
    if (active_ != current) return; // Dropped by that work.
    if (!active_->finished.load(std::memory_order_acquire)) return;
    const bool stopped = active_->worker.get_stop_token().stop_requested();
    active_->worker.join();
    auto run = active_->snapshot(Clock::now());
    run.report = std::move(active_->report);
    active_.reset();
    auto& failure = run.report->outcome.failure;
    if (stopped) {
        // Also when the script finished in the same moment: whoever stopped it expects no change.
        run.state = Run::State::cancelled;
        if (!failure) failure = Failure{.code = "script_cancelled", .message = "The run was cancelled"};
        run.report->outcome.result = {};
    } else if (failure) {
        run.state = Run::State::failed;
    } else {
        run.state = Run::State::finished;
        if (run.publish) {
            try {
                run.revision = commit(run, run.report->commands);
                run.state = Run::State::committed;
            } catch (const Error& error) {
                run.state = Run::State::failed;
                failure = Failure{.code = std::string(code_name(error.code)), .message = error.what()};
            } catch (const std::exception&) {
                run.state = Run::State::failed;
                failure = Failure{.code = "internal", .message = "Could not commit the script"};
            }
        }
    }
    if (run.state != Run::State::finished) {
        // Only a preview that still waits for its commit needs its commands and candidate.
        run.report->commands = {};
        run.report->edit.state.project.reset();
    }
    run.base.project.reset();
    ended_.push_back({std::move(run), now});
    if (ended_.size() > kept) ended_.pop_front();
}

std::optional<Run> ScriptRuns::active() const {
    if (!active_) return {};
    return active_->snapshot(Clock::now());
}

std::size_t ScriptRuns::ended(const std::string& id, const std::string& owner) const {
    const auto found = std::ranges::find_if(ended_, [&](const Ended& item) { return item.run.id == id && item.run.owner == owner; });
    if (found == ended_.end()) throw Error(ErrorCode::missing, "Unknown script run");
    return static_cast<std::size_t>(found - ended_.begin());
}

Run ScriptRuns::find(const std::string& id, const std::string& owner) const {
    if (active_ && active_->run.id == id && active_->run.owner == owner) return active_->snapshot(Clock::now());
    return ended_[ended(id, owner)].run;
}

Run ScriptRuns::commit(const std::string& id, const std::string& owner, const Commit& commit) {
    if (active_ && active_->run.id == id && active_->run.owner == owner)
        throw Error(ErrorCode::conflict, "The script is still running");
    auto& run = ended_[ended(id, owner)].run;
    if (run.state == Run::State::committed) return run;
    if (run.state != Run::State::finished || run.mode != Mode::preview)
        throw Error(ErrorCode::invalid, "Only a finished preview can be committed");
    run.revision = commit(run, run.report->commands);
    run.state = Run::State::committed;
    run.report->commands = {};
    run.report->edit.state.project.reset();
    return run;
}

void ScriptRuns::cancel(const std::string& id, const std::string& owner) {
    if (active_ && active_->run.id == id && active_->run.owner == owner) cancel_active();
    else (void)ended(id, owner);
}

void ScriptRuns::release(const std::string& id, const std::string& owner) {
    if (active_ && active_->run.id == id && active_->run.owner == owner) {
        active_.reset();
        return;
    }
    ended_.erase(ended_.begin() + static_cast<std::ptrdiff_t>(ended(id, owner)));
}

void ScriptRuns::cancel_active() {
    if (active_) active_->worker.request_stop();
}

void ScriptRuns::drop(const std::string& owner) {
    if (active_ && active_->run.owner == owner) active_.reset();
    std::erase_if(ended_, [&](const Ended& item) { return item.run.owner == owner; });
}

void ScriptRuns::clear() {
    active_.reset();
    ended_.clear();
}

} // namespace kj::script
