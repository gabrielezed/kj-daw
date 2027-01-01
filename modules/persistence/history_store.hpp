#pragma once

#include "history_pack.hpp"

#include <kj/persistence.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <thread>

namespace kj {

[[noreturn]] void damaged_history();
bool valid_version_id(std::string_view value);
std::string text_digest(std::string_view bytes);
std::string variants_record(const VersionHistory& history);
std::string checkpoint_record(const Checkpoint& checkpoint);

// The files in PROJECT.kj-history. `music.pack` holds documents and checkpoint records, `variants` names the heads and
// `undo` lists the steps of the last save. The folder that ADR-032 describes, one file per document, stays readable. The
// first write of a checkpoint, a variant or undo steps converts it. The owner holds the writer lock of the project.
class HistoryStore {
public:
    explicit HistoryStore(std::filesystem::path target);
    ~HistoryStore();
    HistoryStore(const HistoryStore&) = delete;
    HistoryStore& operator=(const HistoryStore&) = delete;

    VersionHistory versions();
    bool holds_music(const std::string& snapshot);
    // The document of a checkpoint.
    std::string document(const std::string& snapshot);

    // Stores a checkpoint and moves the heads. When it fails, the history stays as it was.
    void add_checkpoint(const std::string& id, std::string_view document, const VersionHistory& moved);
    void write_variants(const VersionHistory&);

    struct UndoStep {
        bool redo{};
        std::string id;
        std::function<std::string()> document; // Called when the history does not hold the step yet.
    };
    void write_undo(const std::string& base, std::span<const UndoStep> steps);
    // Passes on the steps that were saved with this document, in the order of `write_undo`. False when there are none.
    bool read_undo(const std::string& base, const std::function<void(bool redo, const std::string& id, std::string document)>&);

private:
    std::filesystem::path folder_, pack_file_, variants_, undo_, staging_, fresh_;
    std::filesystem::path old_objects_, old_checkpoints_, kept_;
    std::optional<HistoryPack> pack_;
    std::map<std::string, Checkpoint> records_; // Of the pack.
    bool lost_records_{};
    std::filesystem::file_time_type stamp_{};
    std::uintmax_t size_{};

    std::string get(const std::filesystem::path& file, std::size_t limit) const;
    void put(const std::filesystem::path& file, std::string_view bytes) const;
    HistoryPack& pack();
    void loaded(); // Remembers the file as this object left it.
    bool separate_files() const; // The history still has the layout of ADR-032.
    std::map<std::string, Checkpoint> old_checkpoints() const;
    void prepare();
    void convert();
    void tidy();

    // Forgetting. A worker reads the pack and writes `music.new`. This object then puts it in place at its next write.
    bool leave_kept_{};   // The files of a conversion wait for a later session.
    bool leave_pack_{};   // Forgetting failed in this session.
    std::jthread worker_;
    std::atomic<bool> finished_{};
    struct Work {
        bool shorter{};    // `music.new` holds what was needed when the work began.
        bool all_read{};   // Every version came back from the pack.
    } work_; // The worker's until `finished_`.
    std::vector<std::string> needed();
    void forget();
    void finish_work();
    void drop_kept();
    template<class Change> void change(Change&&);
};

} // namespace kj
