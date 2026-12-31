#pragma once

#include <kj/queries.hpp>
#include <kj/script_run.hpp>
#include <kj/session.hpp>

#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Connects one script with a project. The script edits a private candidate through the public operations and reads it
// through the public queries. Nothing reaches the project before the caller commits the recorded commands.
namespace kj {
class ProcessorDomain;
}

namespace kj::script {

inline constexpr std::size_t max_commands = 20'000, max_created = 50'000, max_caught_errors = 1'000, max_renders = 16;
inline constexpr std::uint64_t max_render_bytes = 96 * 1024 * 1024; // Of the audio that one run keeps.

enum class Mode {
    check,  // Compiles only.
    read,   // Queries, no operations.
    preview // Queries and operations.
};

struct Request {
    std::string source;
    Value args;
    std::optional<std::int64_t> seed; // Chosen and reported when empty.
    std::string saved{}; // Runs this script of the project instead of `source`. Its arguments and seed hold unless given.
    std::string save{};  // Keeps the program under this name in the project, together with what the run changes.
    Mode mode{Mode::preview};
    Limits limits;
};

enum class Listening { render, measure };

// What a client adds to a run. All of them are called on the thread of the run.
struct Hooks {
    std::function<void(const Command&)> before;                  // Before an operation, to load the device it names.
    std::function<void(const DeviceOperation&)> admit;           // Can refuse a device query that reads audio.
    std::function<void(Listening)> admit_listening;             // Can refuse a render or a measurement.
    ProcessorDomain* domain{};                                  // Where the plug-ins of a render live. Outlives the run.
    std::function<void(double fraction, const std::string&)> progress;
    std::map<std::string, std::function<Value(const ValueMap&)>, std::less<>> queries; // Reads that need more than the project.
};

struct Report {
    Outcome outcome; // Also carries a final state that no commit would accept as a failure.
    std::int64_t seed{};
    std::vector<Command> commands;                                     // Empty after a failure.
    std::map<std::string, std::size_t, std::less<>> operations;        // How often each one was applied.
    std::map<std::string, std::vector<std::uint64_t>, std::less<>> created; // The main result of each operation, by kind.
    std::size_t created_total{};
    ScriptId saved{};      // Where the project keeps the program now.
    std::size_t renders{}; // Renders and streamed measurements.
    EditResult edit; // The base after a failure and when nothing changed.
};

// Runs a script on a snapshot. `program` is kj-script. Throws kj::Error for a request that breaks a limit.
Report run_on_project(const std::filesystem::path& program, const Snapshot& base, const DeviceCatalog&, const MediaServices&,
                      const Request&, const Hooks& = {}, std::stop_token = {});

// The JSON report of every client. IDs are text. Notes are only counted.
void write_report(std::ostream&, const Report&, Revision base);

// Lua type annotations of `kj` for editors, generated from the registry.
void write_annotations(std::ostream&);

// False where scripts would run without the system sandbox. Clients refuse to run any there.
bool isolation_available() noexcept;

} // namespace kj::script
