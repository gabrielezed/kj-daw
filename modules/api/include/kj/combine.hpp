#pragma once

#include <kj/devices.hpp>
#include <kj/project.hpp>
#include <kj/session.hpp>

#include <iosfwd>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kj {

// HISTORY-002 (ADR-042): bring the changes of "theirs" since "base" into "ours" as a plan of public operations.
// The plan never writes; callers preview and commit its batch at ours' revision through the normal transaction path.
struct CombineField {
    std::string name, value; // value is a JSON literal, as in kj_commit_transaction fields.
};

struct CombineStep {
    std::string operation;
    std::vector<CombineField> fields;
    std::string record; // The same step as a KJ-EDIT record.
    std::string from;   // Entity key in theirs that the step carries.
};

struct CombineConflict {
    std::string entity, field;
    std::optional<std::string> base, ours, theirs; // JSON literals; absent where the entity is absent.
};

struct CombineIssue {
    std::string entity, field, reason;
};

struct CombinePlan {
    std::vector<CombineStep> steps;
    std::vector<CombineConflict> conflicts;
    std::vector<CombineIssue> unsupported;
    std::vector<std::pair<std::string, std::string>> created; // Entity key in theirs, new key in ours.
    std::vector<std::string> unused_take; // Keys of `take` that matched no conflict, so they changed nothing.
};

inline constexpr std::size_t combine_max_take = 4096;

// `take` lists entity keys whose conflicts resolve to theirs. It does not select what to combine.
CombinePlan combine_projects(const Project& base, const Project& ours, const Project& theirs,
                             std::span<const std::string> take, const DeviceCatalog& = empty_device_catalog,
                             const MediaServices& = no_media_services);
// {"stepCount","operations":[{name,fields}],"batch":"KJ-EDIT 1\n...","created":[{from,to}],"conflicts":[...],"unsupported":[...],"unusedTake":[...]}
void write_combine_plan(std::ostream&, const CombinePlan&);

} // namespace kj
