#pragma once

#include <kj/project.hpp>

#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace kj {

inline constexpr unsigned project_format_version = 40;

Project read_project(std::istream& stream, unsigned* format = nullptr);
void write_project(std::ostream& stream, const Project& project);
Project load_project(const std::filesystem::path& path);
enum class ProjectSaveMode { replace_existing, refuse_existing };
// Refusing leaves an existing target byte-for-byte as it was; replacement is atomic.
void save_project(const std::filesystem::path& path, const Project& project,
                  ProjectSaveMode mode = ProjectSaveMode::replace_existing);

struct ProjectRecovery {
    std::optional<Project> saved;
    std::optional<Project> candidate;
    bool interrupted{};
    unsigned saved_format{};
};

// VARIANT-003 (ADR-138): why KJ kept a state by itself. `none` is one that somebody named.
enum class Moment { none, opened, save, change_music, agent, interval };
std::string_view moment_name(Moment);

// HISTORY-001: an immutable named state of the project. IDs are SHA-256 digests of the checkpoint record,
// so copies of one history can later be compared without coordinated counters.
struct Checkpoint {
    std::string id;
    std::vector<std::string> parents;
    std::string snapshot; // SHA-256 of the stored project document.
    std::string name;
    std::string author;
    std::int64_t created{}; // Milliseconds since the Unix epoch, UTC.
    Moment moment{};
    bool operator==(const Checkpoint&) const = default;
};

// A variant is a named line of checkpoints, the musician-facing form of a branch.
struct Variant {
    std::string name;
    std::string head; // Empty until the first checkpoint.
    bool operator==(const Variant&) const = default;
};

struct VersionHistory {
    std::vector<Checkpoint> checkpoints; // Oldest first.
    std::vector<Variant> variants;
    std::string current;
    std::set<std::string> thinned; // Moments that keep only their record, or lose their music when KJ next tidies up.
};

// The moments that age thins out at `now`: all stay for a day, then the last one of an hour for a week, then the last
// one of a day (UTC). A state that somebody named, the head of a variant and the end of a line always stay.
std::set<std::string> thinned_moments(std::span<const Checkpoint>, std::span<const Variant>, std::int64_t now);
// What a musician can go back to in a variant, newest first: its line without what is thinned out, and the last state of
// each line that left it and belongs to no variant.
std::vector<Checkpoint> moments_of(const VersionHistory&, const std::string& variant);

inline constexpr std::size_t max_checkpoints = 4096; // That still hold music.
inline constexpr std::size_t max_history_records = 65'536;
inline constexpr std::size_t max_variants = 64;
inline constexpr std::size_t max_version_name_bytes = 160;

// Holds publication ownership until closed. Uncoordinated reads can still use load_project.
class ProjectStorage {
public:
    explicit ProjectStorage(const std::filesystem::path& path);
    ~ProjectStorage();
    ProjectStorage(const ProjectStorage&) = delete;
    ProjectStorage& operator=(const ProjectStorage&) = delete;

    const std::filesystem::path& path() const;
    ProjectRecovery open() const;
    // What a save does when the file still has an older format: fail, or first keep its exact bytes beside it (ADR-086).
    enum class OlderFile { refuse, keep_copy };
    // Refuse existing regular files instead of replacing them, also when one appears after this object was opened.
    enum class ExistingFile { replace, refuse };
    void save(const Project& project, OlderFile older = OlderFile::refuse, ExistingFile existing = ExistingFile::replace);
    Project publish_candidate();
    Project keep_saved();
    void copy_candidate(const std::filesystem::path& destination);
    void restore_asset(AudioAssetId, const std::shared_ptr<const AudioAssetContent>&);

    // HISTORY-001 versions live in the sibling PROJECT.kj-history directory and need the writer.
    VersionHistory versions() const;
    static std::string snapshot_id(const Project&);
    static std::string history_token(const VersionHistory&, std::uint64_t epoch);
    // Stores the project as a child of the current variant's head and moves the head. An unchanged
    // project returns the head instead of a duplicate checkpoint, unless KJ kept that head by itself.
    Checkpoint checkpoint(const Project& project, const std::string& name, const std::string& author);
    // The same for a state that KJ keeps by itself. With `from` it follows that checkpoint and moves no head. Recordings
    // that are stored already are not read again. `created` is for a state that waited to be stored.
    Checkpoint keep_moment(const Project& project, Moment why, const std::string& name, const std::string& author,
                           const std::string& from = {}, std::int64_t created = 0);
    Project open_version(const std::string& checkpoint) const;
    // True when the checkpoint holds this music. Solo and the ID counters, which a switch of variant raises, do not count.
    bool holds(const std::string& checkpoint, const Project& project) const;
    // Creates a variant at a checkpoint (empty: the current head) and makes it current.
    void create_variant(const std::string& name, const std::string& from);
    void select_variant(const std::string& name);
    void rename_variant(const std::string& name, const std::string& to);
    // Removes the variant reference only. Its checkpoints stay readable.
    void remove_variant(const std::string& name);

    // HISTORY-001 phase 2: undo and redo entries (oldest first) kept with the saved document, so a reopened
    // project can still undo. They are read back only while the saved file is the one they were written for.
    struct UndoEntries {
        std::vector<std::shared_ptr<const Project>> undo, redo;
    };
    void save_undo(const UndoEntries& entries);
    std::optional<UndoEntries> load_undo() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kj
