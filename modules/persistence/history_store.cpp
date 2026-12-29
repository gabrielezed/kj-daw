#include "history_store.hpp"
#include "storage_files.hpp"

#include <kj/asset_media.hpp>
#include <kj/project_file.hpp>
#include <kj/records.hpp>

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <tuple>

namespace kj {
namespace fs = std::filesystem;

namespace {
constexpr std::size_t checkpoint_bytes = 2048;
constexpr std::size_t variants_bytes = (max_variants + 3) * 512;
constexpr std::size_t undo_record_bytes = 160 * 1024;
constexpr std::size_t max_undo_entries = 64;
constexpr std::size_t conversion_step = 32u << 20; // Compressed bytes held before they are written.
constexpr std::string_view separate_variants = "KJ-VARIANTS 1", packed_variants = "KJ-VARIANTS 2";
constexpr std::string_view separate_undo = "KJ-UNDO 1", packed_undo = "KJ-UNDO 2";

Checkpoint parse_checkpoint(const std::string& id, const std::string& bytes) {
    if (text_digest(bytes) != id) damaged_history();
    std::istringstream input(bytes);
    std::string line;
    Checkpoint result{id, {}, {}, {}, {}, 0};
    try {
        if (!read_record(input, line) || line != "KJ-CHECKPOINT 1") damaged_history();
        while (read_record(input, line)) {
            Record record(line);
            const auto key = record.word();
            if (key == "snapshot") result.snapshot = record.word();
            else if (key == "parent") result.parents.push_back(record.word());
            else if (key == "created") result.created = record.integer<std::int64_t>();
            else if (key == "author") result.author = record.name();
            else if (key == "name") result.name = record.name();
            else damaged_history();
            record.end();
        }
    } catch (const Error&) {
        damaged_history();
    }
    if (!valid_version_id(result.snapshot) || result.parents.size() > 2 ||
        !std::ranges::all_of(result.parents, valid_version_id) || checkpoint_record(result) != bytes)
        damaged_history();
    return result;
}

std::string checked(std::string body) {
    const auto check = text_digest(body);
    return std::move(body) + "check " + check + '\n';
}

// The text before the check line.
std::string without_check(const std::string& bytes) {
    const auto check = bytes.rfind("check ");
    if (check == bytes.npos || bytes.substr(check) != "check " + text_digest(bytes.substr(0, check)) + "\n") damaged_history();
    return bytes.substr(0, check);
}

bool starts_with_line(const std::string& bytes, std::string_view line) {
    return bytes.starts_with(line) && bytes.size() > line.size() && bytes[line.size()] == '\n';
}

// Whether a file starts with this line. False for a missing file.
bool has_format(const fs::path& file, std::size_t limit, std::string_view line) {
    if (!regular_file_exists(file)) return false;
    const auto bytes = read_local_file(file, limit);
    return starts_with_line({bytes.begin(), bytes.end()}, line);
}

void remove_file(const fs::path& file) {
    if (regular_file_exists(file)) fs::remove(file);
}
} // namespace

void damaged_history() { throw Error(ErrorCode::format, "The version history is damaged. Its files were preserved."); }

bool valid_version_id(std::string_view value) {
    return value.size() == 64 && std::ranges::all_of(value, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string text_digest(std::string_view bytes) {
    return sha256({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
}

std::string checkpoint_record(const Checkpoint& checkpoint) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "KJ-CHECKPOINT 1\nsnapshot " << checkpoint.snapshot << '\n';
    for (const auto& parent : checkpoint.parents) out << "parent " << parent << '\n';
    out << "created " << checkpoint.created << '\n'
        << "author " << std::quoted(checkpoint.author) << '\n'
        << "name " << std::quoted(checkpoint.name) << '\n';
    return out.str();
}

std::string variants_record(const VersionHistory& history) {
    std::ostringstream out;
    out << packed_variants << "\ncurrent " << std::quoted(history.current) << '\n';
    for (const auto& variant : history.variants)
        out << "variant " << std::quoted(variant.name) << ' ' << (variant.head.empty() ? "-" : variant.head) << '\n';
    return checked(out.str());
}

HistoryStore::HistoryStore(fs::path target) : folder_(std::move(target)) {
    folder_ += ".kj-history";
    pack_file_ = folder_ / "music.pack";
    variants_ = folder_ / "variants";
    undo_ = folder_ / "undo";
    staging_ = folder_ / "record.tmp";
    fresh_ = folder_ / "music.new";
    old_objects_ = folder_ / "objects";
    old_checkpoints_ = folder_ / "checkpoints";
    kept_ = folder_ / "before-conversion";
}

std::string HistoryStore::get(const fs::path& file, std::size_t limit) const {
    if (!regular_file_exists(file)) damaged_history();
    const auto bytes = read_local_file(file, limit);
    return {bytes.begin(), bytes.end()};
}

// Writes through a flushed staging file and a same-volume move.
void HistoryStore::put(const fs::path& file, std::string_view bytes) const {
    remove_file(staging_);
    try {
        write_new_local_file(staging_, {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
        flush_project_file(staging_);
        storage_checkpoint("history-staged");
        publish_project_file(staging_, file, regular_file_exists(file));
        storage_checkpoint("history-published");
        flush_project_directory(folder_);
    } catch (...) {
        try {
            remove_file(staging_);
            // A directory flush can fail after the atomic move. Keep the workspace aligned with a confirmed publication.
            if (regular_file_exists(file) && get(file, bytes.size()) == bytes) return;
        } catch (const std::exception&) {} // Report why the write failed.
        throw;
    }
}

void HistoryStore::loaded() {
    const bool exists = regular_file_exists(pack_file_);
    size_ = exists ? fs::file_size(pack_file_) : 0;
    stamp_ = exists ? fs::last_write_time(pack_file_) : fs::file_time_type{};
}

HistoryPack& HistoryStore::pack() {
    const bool exists = regular_file_exists(pack_file_);
    if (pack_ && size_ == (exists ? fs::file_size(pack_file_) : 0) &&
        stamp_ == (exists ? fs::last_write_time(pack_file_) : fs::file_time_type{}))
        return *pack_;
    pack_.reset();
    records_.clear();
    HistoryPack read(pack_file_);
    lost_records_ = read.damaged() > 0;
    for (const auto& entry : read.entries()) {
        if (entry.kind != HistoryPack::Kind::checkpoint || records_.contains(entry.id)) continue;
        if (records_.size() == max_checkpoints) throw Error(ErrorCode::limit, "The version history has too many checkpoints");
        if (entry.size > checkpoint_bytes) damaged_history();
        std::string bytes;
        try { bytes = read.read(entry.id); }
        catch (const Error& error) {
            if (error.code != ErrorCode::format) throw;
            lost_records_ = true; // The others stay readable.
            continue;
        }
        records_.emplace(entry.id, parse_checkpoint(entry.id, bytes));
    }
    pack_.emplace(std::move(read));
    loaded();
    return *pack_;
}

bool HistoryStore::separate_files() const {
    if (regular_file_exists(variants_)) return has_format(variants_, variants_bytes, separate_variants);
    // Without variants, checkpoints are what an interrupted first checkpoint left.
    return fs::is_directory(old_checkpoints_) && !fs::is_empty(old_checkpoints_);
}

std::map<std::string, Checkpoint> HistoryStore::old_checkpoints() const {
    validate_recovery_directory(old_checkpoints_);
    std::map<std::string, Checkpoint> found;
    for (const auto& entry : fs::directory_iterator(old_checkpoints_)) {
        const auto id = entry.path().filename().string();
        if (!valid_version_id(id)) damaged_history();
        if (found.size() == max_checkpoints) throw Error(ErrorCode::limit, "The version history has too many checkpoints");
        found.emplace(id, parse_checkpoint(id, get(entry.path(), checkpoint_bytes)));
    }
    return found;
}

VersionHistory HistoryStore::versions() {
    VersionHistory history;
    if (!fs::is_directory(folder_)) return history;
    validate_recovery_directory(folder_);
    const bool separate = separate_files();
    if (!separate) (void)pack();
    const auto found = separate ? old_checkpoints() : records_;
    for (const auto& [id, checkpoint] : found) {
        // A damaged part of the pack loses what it held. The rest of the history stays usable.
        if (separate || !lost_records_)
            for (const auto& parent : checkpoint.parents) if (!found.contains(parent)) damaged_history();
        history.checkpoints.push_back(checkpoint);
    }
    std::ranges::sort(history.checkpoints, [](const Checkpoint& a, const Checkpoint& b) {
        return std::tie(a.created, a.id) < std::tie(b.created, b.id);
    });
    if (!regular_file_exists(variants_)) {
        if (!history.checkpoints.empty()) damaged_history();
        return history;
    }
    std::istringstream input(without_check(get(variants_, variants_bytes)));
    std::string line;
    try {
        if (!read_record(input, line) || line != (separate ? separate_variants : packed_variants) || !read_record(input, line))
            damaged_history();
        Record current(line);
        if (current.word() != "current") damaged_history();
        history.current = current.name();
        current.end();
        while (read_record(input, line)) {
            Record record(line);
            if (record.word() != "variant") damaged_history();
            Variant variant{record.name(), record.word()};
            record.end();
            if (variant.head == "-") variant.head.clear();
            else if (!found.contains(variant.head)) damaged_history();
            if (std::ranges::find(history.variants, variant.name, &Variant::name) != history.variants.end()) damaged_history();
            history.variants.push_back(std::move(variant));
        }
    } catch (const Error&) {
        damaged_history();
    }
    if (history.variants.empty() || history.variants.size() > max_variants ||
        std::ranges::find(history.variants, history.current, &Variant::name) == history.variants.end())
        damaged_history();
    return history;
}

std::string HistoryStore::document(const std::string& snapshot) {
    if (!separate_files()) {
        if (!pack().contains(snapshot))
            throw Error(ErrorCode::format, "The music of this version is lost. The rest of the history can be used.");
        return pack().read(snapshot);
    }
    validate_recovery_directory(old_objects_);
    auto bytes = get(old_objects_ / snapshot, max_project_bytes);
    if (text_digest(bytes) != snapshot) damaged_history();
    return bytes;
}

// What a failed change appended is cut off again, so that no checkpoint appears without its variant.
template<class Change> void HistoryStore::change(Change&& write) {
    const auto before = pack().bytes();
    try {
        write(*pack_);
        loaded();
    } catch (...) {
        pack_.reset();
        try {
            if (regular_file_exists(pack_file_) && fs::file_size(pack_file_) > before) append_local_file(pack_file_, before, {});
        } catch (const std::exception&) {} // Report why the change failed.
        throw;
    }
}

void HistoryStore::prepare() {
    fs::create_directory(folder_);
    validate_recovery_directory(folder_);
    remove_file(staging_);
    if (separate_files()) convert();
}

// Packs the documents and checkpoints of ADR-032. The variants file is the last to change, so until then the old history
// counts and an interrupted conversion starts again.
void HistoryStore::convert() {
    const auto history = versions();
    remove_file(fresh_);
    {
        HistoryPack fresh(fresh_);
        std::map<std::string, std::string> snapshots; // Of each checkpoint.
        std::string last;
        for (const auto& checkpoint : history.checkpoints) {
            std::vector<std::string> bases;
            for (const auto& parent : checkpoint.parents)
                if (const auto found = snapshots.find(parent); found != snapshots.end()) bases.push_back(found->second);
            if (!last.empty()) bases.push_back(last);
            snapshots.emplace(checkpoint.id, checkpoint.snapshot);
            if (!fresh.contains(checkpoint.snapshot)) {
                // A document that cannot be read now stays in the old files. Its checkpoint keeps its place.
                std::string bytes;
                try { bytes = document(checkpoint.snapshot); }
                catch (const Error& error) { if (error.code != ErrorCode::format) throw; }
                if (!bytes.empty()) last = fresh.add(HistoryPack::Kind::document, bytes, bases);
            }
            (void)fresh.add(HistoryPack::Kind::checkpoint, checkpoint_record(checkpoint));
            if (fresh.prepared() >= conversion_step) fresh.commit();
        }
        fresh.commit();
    }
    storage_checkpoint("conversion-written");
    if (regular_file_exists(fresh_)) {
        // Again from the disk, each one against its SHA-256.
        const HistoryPack fresh(fresh_);
        for (const auto& entry : fresh.entries()) (void)fresh.read(entry.id);
        for (const auto& checkpoint : history.checkpoints) if (!fresh.contains(checkpoint.id)) damaged_history();
        pack_.reset();
        publish_project_file(fresh_, pack_file_, regular_file_exists(pack_file_));
        flush_project_directory(folder_);
        storage_checkpoint("conversion-pack");
    }
    put(variants_, variants_record(history));
    storage_checkpoint("conversion-done");
}

// Runs once nothing refers to the separate files any more. Those of a converted history are kept aside. Undo steps alone
// were replaced by the ones just saved.
void HistoryStore::tidy() try {
    const bool checkpoints = fs::is_directory(old_checkpoints_), objects = fs::is_directory(old_objects_);
    if ((!checkpoints && !objects) || separate_files() || has_format(undo_, undo_record_bytes, separate_undo)) return;
    if (checkpoints && !fs::is_empty(old_checkpoints_)) {
        if (fs::exists(fs::symlink_status(kept_ / "checkpoints"))) return;
        fs::create_directory(kept_);
        validate_recovery_directory(kept_);
        // The checkpoints go last, because they say that a conversion is being put aside.
        if (objects) fs::rename(old_objects_, kept_ / "objects");
        storage_checkpoint("conversion-aside");
        fs::rename(old_checkpoints_, kept_ / "checkpoints");
        flush_project_directory(folder_);
        return;
    }
    if (objects) {
        validate_recovery_directory(old_objects_);
        for (const auto& entry : fs::directory_iterator(old_objects_))
            if (valid_version_id(entry.path().filename().string()) && regular_file_exists(entry.path())) fs::remove(entry.path());
        if (fs::is_empty(old_objects_)) fs::remove(old_objects_);
    }
    if (checkpoints) fs::remove(old_checkpoints_);
} catch (const fs::filesystem_error&) {
    // Another program holds one of the files. The next save tries again.
}

void HistoryStore::add_checkpoint(const std::string& id, std::string_view document, const VersionHistory& moved) {
    prepare();
    // A crash after the first checkpoint must find the variants that it belongs to.
    if (!regular_file_exists(variants_)) {
        auto empty = moved;
        for (auto& variant : empty.variants) variant.head.clear();
        put(variants_, variants_record(empty));
    }
    const auto added = std::ranges::find(moved.checkpoints, id, &Checkpoint::id);
    if (added == moved.checkpoints.end()) throw Error(ErrorCode::missing, "Checkpoint does not exist");
    change([&](HistoryPack& pack) {
        std::vector<std::string> bases;
        for (const auto& parent : added->parents)
            if (const auto found = records_.find(parent); found != records_.end()) bases.push_back(found->second.snapshot);
        for (auto entry = pack.entries().rbegin(); entry != pack.entries().rend(); ++entry)
            if (entry->kind == HistoryPack::Kind::document) {
                bases.push_back(entry->id);
                break;
            }
        if (pack.add(HistoryPack::Kind::document, document, bases) != added->snapshot ||
            pack.add(HistoryPack::Kind::checkpoint, checkpoint_record(*added)) != id)
            throw Error(ErrorCode::invalid, "The checkpoint does not match its document");
        pack.commit();
        storage_checkpoint("history-before-head");
        put(variants_, variants_record(moved));
        records_.emplace(id, *added);
    });
}

void HistoryStore::write_variants(const VersionHistory& history) {
    prepare();
    put(variants_, variants_record(history));
}

void HistoryStore::write_undo(const std::string& base, std::span<const UndoStep> steps) {
    prepare();
    std::ostringstream record;
    record << packed_undo << "\nbase " << base << '\n';
    change([&](HistoryPack& pack) {
        std::string last;
        for (const auto& entry : pack.entries()) if (entry.kind == HistoryPack::Kind::document) last = entry.id;
        for (const auto& step : steps) {
            // A step that an older KJ wrote gets a new ID, because its document now has the present format.
            last = pack.contains(step.id) ? step.id : pack.add(HistoryPack::Kind::document, step.document(), std::span(&last, 1));
            record << (step.redo ? "redo " : "undo ") << last << '\n';
        }
        pack.commit();
        storage_checkpoint("undo-before-list");
        put(undo_, checked(record.str()));
    });
    tidy();
}

bool HistoryStore::read_undo(const std::string& base,
                             const std::function<void(bool, const std::string&, std::string)>& step) {
    if (!fs::is_directory(folder_) || !regular_file_exists(undo_)) return false;
    std::istringstream input(without_check(get(undo_, undo_record_bytes)));
    std::string line;
    if (!read_record(input, line) || (line != separate_undo && line != packed_undo)) damaged_history();
    // An older KJ writes its undo steps as separate files, also beside a pack.
    const bool separate = line == separate_undo;
    if (!read_record(input, line)) damaged_history();
    Record first(line);
    if (first.word() != "base") damaged_history();
    // Entries belong to one saved document. A file saved elsewhere starts without them.
    if (first.word() != base) return false;
    std::size_t undo{}, redo{};
    while (read_record(input, line)) {
        Record record(line);
        const auto kind = record.word();
        const auto id = record.word();
        record.end();
        if ((kind != "undo" && kind != "redo") || !valid_version_id(id)) damaged_history();
        if (++(kind == "undo" ? undo : redo) > max_undo_entries) damaged_history();
        auto document = separate ? get(old_objects_ / id, max_project_bytes) : pack().read(id);
        if (separate && text_digest(document) != id) damaged_history();
        step(kind == "redo", id, std::move(document));
    }
    return true;
}

} // namespace kj
