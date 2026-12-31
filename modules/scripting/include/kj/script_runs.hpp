#pragma once

#include <kj/script_project.hpp>

#include <chrono>
#include <deque>
#include <filesystem>
#include <memory>

// Scripts of an open project. One run is active at a time, on its own worker thread, and nobody waits for it. Every
// member function belongs to the thread that owns the project, which calls service() regularly.
namespace kj::script {

// Another run is active. A client may know its step name and age, nothing else.
struct RunBusy {
    std::string step;
    std::chrono::milliseconds elapsed{};
};

struct RunRequest {
    std::string id, owner;
    std::string step{"Script"};
    Snapshot base;
    Request request;
    bool publish{}; // Commits as soon as the script has finished.
    // Asked on the worker: does this operation need `prepare` first? Then `prepare` runs inside service().
    std::function<bool(const Command&)> needs_preparation;
    std::function<void(const Command&)> prepare;
    std::function<void(const DeviceOperation&)> admit; // On the worker.
    std::function<void(Listening)> admit_listening;    // On the worker.
    ProcessorDomain* domain{};                         // Of the renders.
    std::map<std::string, std::function<Value(const ValueMap&)>, std::less<>> queries; // Inside service().
};

struct Run {
    enum class State { running, finished, committed, failed, cancelled };
    std::string id, owner, step;
    Mode mode{};
    bool publish{};
    State state{State::running};
    Snapshot base;
    std::chrono::milliseconds elapsed{};
    double progress{};
    std::string progress_text{};
    std::optional<Report> report{};     // Once it has ended.
    std::optional<Revision> revision{}; // The one that its commit made.
};

class ScriptRuns {
public:
    using Clock = std::chrono::steady_clock;
    // Publishes the commands of a run as one undo step on its original base, or throws kj::Error.
    using Commit = std::function<Revision(const Run&, std::span<const Command>)>;
    static constexpr std::size_t kept = 4; // Ended runs.
    static constexpr std::chrono::minutes lifetime{10};

    ScriptRuns(std::filesystem::path program, const DeviceCatalog&, const MediaServices&);
    ~ScriptRuns(); // Stops the active run and waits for its process.
    ScriptRuns(const ScriptRuns&) = delete;
    ScriptRuns& operator=(const ScriptRuns&) = delete;

    void start(RunRequest); // Throws RunBusy.
    // Answers the worker, collects a run that has ended and drops old ones.
    void service(const Commit&, Clock::time_point now = Clock::now());

    std::optional<Run> active() const;
    // These throw kj::Error for a run that does not exist or belongs to another client.
    Run find(const std::string& id, const std::string& owner) const;
    // Publishes a finished preview exactly as it ran. Doing it again changes nothing.
    Run commit(const std::string& id, const std::string& owner, const Commit&);
    void cancel(const std::string& id, const std::string& owner); // Later service() collects it.
    void release(const std::string& id, const std::string& owner);

    void cancel_active(); // By the musician.
    void drop(const std::string& owner);
    void clear();

private:
    struct Active;
    struct Ended {
        Run run;
        Clock::time_point since;
    };
    std::size_t ended(const std::string& id, const std::string& owner) const; // Its position.

    std::filesystem::path program_;
    const DeviceCatalog& devices_;
    const MediaServices& media_;
    std::deque<Ended> ended_;
    std::shared_ptr<Active> active_; // Shared, because the work that a script asks for can drop its run.
};

// The JSON state of a run, with its full report once it has ended.
void write_run(std::ostream&, const Run&);

} // namespace kj::script
