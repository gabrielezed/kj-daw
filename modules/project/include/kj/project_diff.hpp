#pragma once

#include <kj/project.hpp>

#include <iosfwd>
#include <string>
#include <vector>

namespace kj {

// HISTORY-002 (ADR-041): a project as entities keyed by kind and stable ID, with named fields whose values are
// JSON literals. Solo is listening state (ADR-073), so it is no field. Order is an explicit "position" field where it is musical; nothing is keyed by array position.
struct EntityField {
    std::string name, value;
};

struct ProjectEntity {
    std::string key, kind;
    std::vector<EntityField> fields; // Sorted by name.
};

std::vector<ProjectEntity> project_entities(const Project&);
// A number that changes with the content of a sound. It is not a content address.
std::uint64_t sound_mark(const SoundContent&);

enum class EntityChangeKind { added, removed, changed };

struct FieldChange {
    std::string name;
    std::optional<std::string> before, after; // Absent when the field exists on one side only.
};

struct EntityChange {
    std::string key, kind;
    EntityChangeKind change;
    std::vector<FieldChange> fields; // Every field of an added or removed entity; the differing ones otherwise.
};

struct ProjectDiff {
    std::vector<EntityChange> changes; // Ordered by kind, then key.
};

inline constexpr std::size_t project_diff_max_entities = 4096;

ProjectDiff diff_projects(const Project& before, const Project& after);
// {"changeCount":N,"summary":{kind:{"added":a,"removed":r,"changed":c}},"truncated":bool,"changes":[...]}
void write_project_diff(std::ostream&, const ProjectDiff&);

struct DiffPage {
    std::size_t offset{}, entities{}, fields{}; // At most this many entities, and fields of each one.
};
// What changed between two revisions of one session (ADR-073), or that `before` is no longer held:
// {"since":"4","revision":"7","available":true,"changeCount":N,"summary":{...},"changes":[...],"nextOffset":null}
// {"since":"4","revision":"900","available":false,"reason":"..."}
// An entity whose fields were cut also has "omittedFields".
void write_revision_changes(std::ostream&, std::uint64_t since, std::uint64_t revision, const Project* before,
                            const Project& after, const DiffPage&);

} // namespace kj
