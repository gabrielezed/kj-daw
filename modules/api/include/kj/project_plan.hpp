#pragma once

#include <kj/combine.hpp>
#include <kj/session.hpp>

#include <iosfwd>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace kj {

// AGENT-002 (ADR-059): the fewest public operations that turn a project into the one a document describes.
// The document is JSON with "groups", "tracks" and "master". It states only what it wants to be true: whatever it
// leaves out stays as it is, and only an entry with "remove": true deletes anything.
struct UntouchedEntity {
    std::string kind; // "track", "group" or "insert".
    std::uint64_t channel{}; // Of an insert; zero is the master.
    std::uint64_t id{};
    std::string name; // The type of an insert.
};

struct ProjectPlan {
    // `from` holds the place in the document, such as tracks[2].inserts[0]. Field values are JSON as
    // kj_commit_transaction takes them, with IDs as strings.
    std::vector<CombineStep> steps;
    std::map<std::string, std::uint64_t> names; // "$lead" and the ID it stands for.
    std::vector<UntouchedEntity> untouched;     // Not in the document. Inserts only for channels that list theirs.
};

inline constexpr std::size_t max_plan_document_bytes = 64 * 1024;

ProjectPlan plan_project(const Project&, std::string_view document, const DeviceCatalog& = empty_device_catalog);
// The device types a document assigns or inserts, so a host can load them before planning.
struct PlanTypes { std::vector<std::string> instruments, effects; };
PlanTypes plan_types(std::string_view document);
// The commands of every step, for one atomic edit.
std::vector<Command> plan_commands(const ProjectPlan&);
// {"stepCount","operations":[{name,from,fields}],"names":{"$lead":"3"},"untouched":[...]}
void write_project_plan(std::ostream&, const ProjectPlan&);

} // namespace kj
