#include "history_store.hpp"
#include "storage_files.hpp"

#include <kj/persistence.hpp>

#include <kj/asset_media.hpp>
#include <kj/project_file.hpp>
#include <kj/records.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <iomanip>
#include <fstream>
#include <map>
#include <sstream>

namespace kj {
namespace fs = std::filesystem;

fs::path asset_directory(fs::path project) {
    project += ".kj-assets";
    return project;
}

void resolve_assets(Project& project, std::span<const fs::path> folders) {
    std::map<std::string_view, std::size_t> positions;
    std::vector<AssetLoad> loads;
    for (const auto& asset : project.assets)
        if (positions.try_emplace(asset.metadata.digest, loads.size()).second) loads.push_back({&asset.metadata});
    AssetMedia::load_all(loads, folders);
    for (auto& asset : project.assets) {
        const auto& load = loads[positions.at(asset.metadata.digest)];
        asset.content = load.content;
        asset.issue = load.issue;
    }
}

namespace {

constexpr auto project_bytes = max_project_bytes;
constexpr std::size_t journal_bytes = 512;

[[noreturn]] void inconsistent() {
    throw Error(ErrorCode::format, "Recovery files disagree. The saved project and recovery files were preserved.");
}

std::string read_bytes(const fs::path& path, std::size_t limit) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw Error(ErrorCode::io, "Cannot read project or recovery file");
    std::string bytes;
    std::array<char, 8192> chunk{};
    while (input.read(chunk.data(), chunk.size()) || input.gcount()) {
        const auto count = static_cast<std::size_t>(input.gcount());
        if (count > limit - bytes.size()) throw Error(ErrorCode::limit, "Project or recovery file is too large");
        bytes.append(chunk.data(), count);
    }
    if (input.bad() || !input.eof()) throw Error(ErrorCode::io, "Cannot complete project file read");
    return bytes;
}

std::string fingerprint(std::string_view bytes) {
    // Length and FNV-1a detect accidental damage. This is a local integrity check.
    auto hash = std::uint64_t{14695981039346656037ull};
    for (const auto byte : bytes) {
        hash ^= static_cast<unsigned char>(byte);
        hash *= 1099511628211ull;
    }
    return std::to_string(bytes.size()) + ":" + std::to_string(hash);
}

struct Document {
    Project project;
    std::string digest;
    unsigned format;
};

std::optional<Document> document(const fs::path& path) {
    if (!regular_file_exists(path)) return {};
    auto bytes = read_bytes(path, project_bytes);
    auto digest = fingerprint(bytes);
    std::istringstream input(std::move(bytes));
    unsigned format{};
    auto project = read_project(input, &format);
    return Document{std::move(project), std::move(digest), format};
}

std::string digest_of(const std::optional<Document>& value) {
    return value ? value->digest : "-";
}

bool valid_digest(std::string_view value) {
    const auto colon = value.find(':');
    if (colon == value.npos) return false;
    const auto number = [](std::string_view token, std::uint64_t limit) {
        std::uint64_t result{};
        const auto end = token.data() + token.size();
        const auto parsed = std::from_chars(token.data(), end, result);
        return parsed.ec == std::errc{} && parsed.ptr == end && result <= limit;
    };
    return number(value.substr(0, colon), project_bytes) &&
           number(value.substr(colon + 1), UINT64_MAX);
}

fs::path recovery_directory(const fs::path& target) {
    auto folder = target;
    folder += ".kj-recovery";
    fs::create_directory(folder);
    validate_recovery_directory(folder);
    return folder;
}

void stage(const fs::path& file, const auto& write) {
    if (regular_file_exists(file)) inconsistent();
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    if (!output) throw Error(ErrorCode::io, "Cannot stage project save");
    write(output);
    output.close();
    if (!output) throw Error(ErrorCode::io, "Cannot complete staged project write");
}

void remove_record(const fs::path& file) {
    if (regular_file_exists(file)) fs::remove(file);
}

void put_record(const fs::path& file, const std::string& data) {
    stage(file, [&](auto& output) { output << data << fingerprint(data) << '\n'; });
    flush_project_file(file);
}

std::string get_record(const fs::path& file) {
    auto bytes = read_bytes(file, journal_bytes);
    if (bytes.empty() || bytes.back() != '\n') inconsistent();
    const auto split = bytes.rfind('\n', bytes.size() - 2);
    if (split == bytes.npos || split + 1 == bytes.size()) inconsistent();
    const auto data = std::string_view(bytes).substr(0, split + 1);
    if (std::string_view(bytes).substr(split + 1) != fingerprint(data) + "\n") inconsistent();
    bytes.resize(split + 1);
    return bytes;
}

void resolve_assets(Project& project, const fs::path& target) {
    const std::array folders{asset_directory(target)};
    kj::resolve_assets(project, folders);
}

void verify_object(const fs::path& path, const AudioAssetMetadata& media) try {
    const auto bytes = read_local_file(path, static_cast<std::size_t>(media.bytes));
    if (bytes.size() != media.bytes || sha256(bytes) != media.digest)
        throw Error(ErrorCode::format, "Managed audio object failed digest verification");
} catch (const Error& error) {
    if (error.code == ErrorCode::limit)
        throw Error(ErrorCode::format, "Managed audio object has an unexpected length");
    throw;
}

} // namespace

struct ProjectStorage::Impl {
    explicit Impl(const fs::path& path)
        : target(project_target(path)), folder(recovery_directory(target)), lock(folder / "writer"),
          intent(folder / "intent"), ready(folder / "ready"), pending(folder / "record.tmp"),
          candidate(folder / "candidate"), media_stage(folder / "asset.tmp"), history(target) {
        auto current = inspect();
        base = digest_of(current.saved);
        proposed = digest_of(current.candidate);
        interrupted = current.interrupted;
        if (current.confirmed) clean_confirmed();
        else if (interrupted && !current.candidate) clean();
        remove_record(media_stage);
    }

    struct State {
        std::optional<Document> saved;
        std::optional<Document> candidate;
        bool interrupted{};
        bool confirmed{};
    };

    State inspect() const {
        validate_recovery_directory(folder);
        for (const auto& entry : fs::directory_iterator(folder)) {
            const auto name = entry.path().filename();
            if (name != "writer" && name != intent.filename() && name != ready.filename() &&
                name != pending.filename() && name != candidate.filename() && name != media_stage.filename())
                inconsistent();
        }
        State result{document(target), {}, false, false};
        const bool has_intent = regular_file_exists(intent);
        const bool has_ready = regular_file_exists(ready);
        const bool has_pending = regular_file_exists(pending);
        const bool has_candidate = regular_file_exists(candidate);
        if (!has_intent && !has_ready) {
            if (has_candidate) inconsistent();
            // record.tmp without an intent may be an uncommitted prepare record.
            if (has_pending) {
                if (get_record(pending) != intent_data(digest_of(result.saved))) inconsistent();
                result.interrupted = true;
            }
            return result;
        }

        const auto prefix = "KJ-SAVE 1\n" + lock.identity() + "\n";
        const auto record = has_ready ? get_record(ready) : std::string{};
        const auto prior_end = record.find('\n', prefix.size());
        if (has_ready && (prior_end == record.npos || has_pending)) inconsistent();
        const auto prepare = has_intent ? get_record(intent) : record.substr(0, prior_end + 1);
        if (!prepare.starts_with(prefix)) inconsistent();
        const auto prior = prepare.substr(prefix.size(), prepare.size() - prefix.size() - 1);
        if (prior != "-" && !valid_digest(prior)) inconsistent();
        const auto published = digest_of(result.saved);
        if (!has_ready) {
            if (prior != published) inconsistent();
            result.interrupted = true;
            return result;
        }

        if (!record.starts_with(prepare)) inconsistent();
        if (record.size() <= prepare.size()) inconsistent();
        const auto next = record.substr(prepare.size(), record.size() - prepare.size() - 1);
        if (!valid_digest(next)) inconsistent();
        if (!has_candidate) {
            if (next != published) inconsistent();
            result.confirmed = true;
        } else {
            if (!has_intent || prior != published) inconsistent();
            result.candidate = document(candidate);
            if (digest_of(result.candidate) != next) inconsistent();
            result.interrupted = true;
        }
        return result;
    }

    State unchanged() const {
        auto current = inspect();
        if (digest_of(current.saved) != base || digest_of(current.candidate) != proposed)
            throw Error(ErrorCode::conflict, "The project changed on disk. Save As to preserve your edits.");
        return current;
    }

    std::string intent_data(const std::string& prior) const {
        return "KJ-SAVE 1\n" + lock.identity() + "\n" + prior + "\n";
    }

    void write_marker(const fs::path& marker, const std::string& data) const {
        put_record(pending, data);
        publish_project_file(pending, marker, false);
        flush_project_directory(folder);
    }

    void clean() const {
        remove_record(pending);
        remove_record(candidate);
        remove_record(intent);
        flush_project_directory(folder);
    }

    void clean_confirmed() const {
        remove_record(intent);
        flush_project_directory(folder);
        storage_checkpoint("confirmation-cleanup");
        remove_record(ready);
        flush_project_directory(folder);
    }

    void discard() {
        // Removing the ready marker withdraws consent to publish before deleting the payload.
        remove_record(ready);
        flush_project_directory(folder);
        storage_checkpoint("recovery-discard");
        clean();
        proposed = "-";
        interrupted = false;
    }

    void publish_object(const AudioAssetMetadata& media, const AudioAssetContent& content, bool restore) const {
        const auto directory = asset_directory(target);
        fs::create_directory(directory);
        validate_recovery_directory(directory);
        const auto object = directory / media.digest;
        const auto exists = regular_file_exists(object);
        if (exists) {
            try {
                verify_object(object, media);
                flush_project_file(object);
                flush_project_directory(directory);
                return;
            } catch (const Error& error) {
                if (!restore || error.code != ErrorCode::format) throw;
            }
        }
        remove_record(media_stage);
        try {
            write_new_local_file(media_stage, content.encoded());
            storage_checkpoint("asset-staged");
            verify_object(media_stage, media);
            flush_project_file(media_stage);
            publish_project_file(media_stage, object, exists);
            flush_project_directory(folder);
            flush_project_directory(directory);
            flush_project_directory(target.parent_path());
            verify_object(object, media);
            storage_checkpoint("asset-published");
        } catch (...) {
            remove_record(media_stage);
            throw;
        }
    }

    // ADR-086: the exact file of an older format stays beside the project before the first save replaces it.
    void keep_original(unsigned format) const {
        const auto bytes = read_bytes(target, project_bytes);
        if (fingerprint(bytes) != base)
            throw Error(ErrorCode::conflict, "The project changed on disk. Save As to preserve your edits.");
        for (int copy = 1;; ++copy) {
            auto kept = target;
            kept += ".format-" + std::to_string(format) + (copy == 1 ? "" : "-" + std::to_string(copy)) + ".bak";
            if (fs::exists(fs::symlink_status(kept))) {
                // An interrupted save may have kept this file already.
                if (fs::is_regular_file(fs::symlink_status(kept)) && fs::file_size(kept) == bytes.size() &&
                    read_bytes(kept, project_bytes) == bytes) return;
                continue;
            }
            remove_record(media_stage);
            try {
                write_new_local_file(media_stage, {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
                flush_project_file(media_stage);
                publish_project_file(media_stage, kept, false);
                flush_project_directory(target.parent_path());
            } catch (...) {
                remove_record(media_stage);
                throw;
            }
            storage_checkpoint("original-kept");
            return;
        }
    }

    void ensure_assets(const Project& project, const std::optional<Document>& saved, bool stage_content) const {
        std::map<std::string_view, const AudioAssetMetadata*> prior;
        std::map<std::string_view, const AudioAsset*> unique;
        if (saved)
            for (const auto& asset : saved->project.assets) prior.emplace(asset.metadata.digest, &asset.metadata);
        for (const auto& asset : project.assets) {
            const auto [entry, first] = unique.try_emplace(asset.metadata.digest, &asset);
            if (!first && asset.content) entry->second = &asset;
        }
        for (const auto& [digest, asset] : unique) {
            if (stage_content && asset->content) {
                publish_object(asset->metadata, *asset->content, false);
            } else if (const auto found = prior.find(digest); found == prior.end() || *found->second != asset->metadata) {
                const auto directory = asset_directory(target);
                const auto object = directory / asset->metadata.digest;
                verify_object(object, asset->metadata);
                flush_project_file(object);
                flush_project_directory(directory);
            }
        }
    }

    // The recordings of a moment. The name of a file is the digest of its content and opening verifies it, so one of the
    // right length is not read again: KJ keeps moments while the musician works.
    void ensure_present(const Project& project) const {
        for (const auto& asset : project.assets) {
            if (!asset.content) continue;
            const auto object = asset_directory(target) / asset.metadata.digest;
            if (!regular_file_exists(object) || fs::file_size(object) != asset.metadata.bytes)
                publish_object(asset.metadata, *asset.content, false);
        }
    }

    void publish(const std::string& expected, ExistingFile existing = ExistingFile::replace) {
        storage_checkpoint("before-publication");
        const auto current = inspect();
        if (digest_of(current.saved) != base || digest_of(current.candidate) != expected)
            throw Error(ErrorCode::conflict, "Publication inputs changed. Recovery files were preserved.");
        ensure_assets(current.candidate->project, current.saved, false);
        const auto wrap_failure = [&](const std::exception& failure) {
            bool prior_intact = false;
            try {
                const auto after_failure = inspect();
                prior_intact = digest_of(after_failure.saved) == base &&
                               digest_of(after_failure.candidate) == expected;
            } catch (const std::exception&) {
                // A failed observation leaves publication unconfirmed.
            }
            const auto message = prior_intact ? "Save failed. The previous state and recovery candidate were kept. "
                                              : "Save could not be confirmed. Reopen to check recovery. ";
            return Error(ErrorCode::io, message + std::string(failure.what()));
        };
        try {
            publish_project_file(candidate, target, base != "-");
            storage_checkpoint("after-publication");
            flush_project_directory(folder);
            flush_project_directory(target.parent_path());
            if (!inspect().confirmed) inconsistent();
            storage_checkpoint("publication-confirmed");
        } catch (const Error& error) {
            if (existing == ExistingFile::refuse && base == "-" && error.code == ErrorCode::conflict)
                throw; // Saving the caller removes its refused first-save staging and propagates the conflict.
            throw wrap_failure(error);
        } catch (const std::exception& error) {
            throw wrap_failure(error);
        }
        base = expected;
        proposed = "-";
        interrupted = false;
        clean_confirmed();
    }

    fs::path target, folder;
    ProjectWriterLock lock;
    // Document digests of undo entries already written, by entry identity.
    std::map<const Project*, std::pair<std::weak_ptr<const Project>, std::string>> digests;
    fs::path intent, ready, pending, candidate, media_stage;
    std::string base, proposed;
    bool interrupted{};
    HistoryStore history;
};

ProjectStorage::ProjectStorage(const fs::path& path) try : impl_(std::make_unique<Impl>(path)) {
} catch (const fs::filesystem_error& error) {
    throw Error(ErrorCode::io, "Cannot open project for saving: " + error.code().message());
}
ProjectStorage::~ProjectStorage() = default;
const fs::path& ProjectStorage::path() const { return impl_->target; }

ProjectRecovery ProjectStorage::open() const {
    auto current = impl_->unchanged();
    ProjectRecovery result{{}, {}, impl_->interrupted};
    if (current.saved) {
        result.saved_format = current.saved->format;
        result.saved = std::move(current.saved->project);
        resolve_assets(*result.saved, impl_->target);
    }
    if (current.candidate) {
        result.candidate = std::move(current.candidate->project);
        resolve_assets(*result.candidate, impl_->target);
    }
    return result;
}

void ProjectStorage::save(const Project& project, OlderFile older, ExistingFile existing) {
    auto& store = *impl_;
    validate(project);
    if (existing == ExistingFile::refuse && regular_file_exists(store.target))
        throw Error(ErrorCode::conflict, "Output project file already exists. Choose a new file or pass --overwrite.");
    const auto current = store.unchanged();
    const bool upgrade = current.saved && current.saved->format < project_format_version;
    if (upgrade && older == OlderFile::refuse)
        throw Error(ErrorCode::version, "Save to a new project file to preserve the original format");
    if (current.candidate || current.confirmed)
        throw Error(ErrorCode::conflict, "Resolve the interrupted save before saving to this project.");
    if (current.interrupted) store.clean();
    store.ensure_assets(project, current.saved, true);
    if (upgrade) store.keep_original(current.saved->format);

    const auto prepare = store.intent_data(store.base);
    flush_project_directory(store.target.parent_path());
    store.write_marker(store.intent, prepare);
    storage_checkpoint("before-payload");
    stage(store.candidate, [&](auto& output) { write_project(output, project); });
    storage_checkpoint("payload-written");
    const auto checked = document(store.candidate);
    if (!checked) inconsistent();
    storage_checkpoint("payload-validated");
    flush_project_file(store.candidate);
    storage_checkpoint("payload-flushed");
    store.write_marker(store.ready, prepare + checked->digest + '\n');
    store.proposed = checked->digest;
    store.interrupted = true;
    storage_checkpoint("ready");
    try {
        store.publish(checked->digest, existing);
    } catch (const Error& error) {
        if (existing == ExistingFile::refuse && store.base == "-" && error.code == ErrorCode::conflict) {
            // A file that appeared under a refused new output is not ours to recover. Remove only our staging.
            try { store.discard(); } catch (...) {}
        }
        throw;
    }
}

Project ProjectStorage::publish_candidate() {
    auto current = impl_->unchanged();
    if (!current.candidate) throw Error(ErrorCode::conflict, "No validated candidate to recover");
    storage_checkpoint("recovery-started");
    impl_->publish(current.candidate->digest);
    resolve_assets(current.candidate->project, impl_->target);
    return std::move(current.candidate->project);
}

Project ProjectStorage::keep_saved() {
    auto current = impl_->unchanged();
    if (!current.saved || !current.candidate)
        throw Error(ErrorCode::conflict, "No saved project and candidate to choose between");
    impl_->discard();
    resolve_assets(current.saved->project, impl_->target);
    return std::move(current.saved->project);
}

void ProjectStorage::copy_candidate(const fs::path& destination) {
    auto current = impl_->unchanged();
    if (!current.candidate) throw Error(ErrorCode::conflict, "No validated candidate to copy");
    ProjectStorage copy(destination);
    if (copy.open().saved) throw Error(ErrorCode::conflict, "Choose a new file to preserve the recovered copy");
    resolve_assets(current.candidate->project, impl_->target);
    copy.save(current.candidate->project);
}

void ProjectStorage::restore_asset(AudioAssetId id, const std::shared_ptr<const AudioAssetContent>& source) {
    const auto current = impl_->unchanged();
    const auto* saved = current.saved ? find_asset(current.saved->project, id) : nullptr;
    const auto* candidate = current.candidate ? find_asset(current.candidate->project, id) : nullptr;
    if (!saved && !candidate) throw Error(ErrorCode::missing, "Audio asset does not exist in this project");
    if (!source || ((!saved || saved->metadata != source->metadata()) &&
                    (!candidate || candidate->metadata != source->metadata())))
        throw Error(ErrorCode::invalid, "Select a copy of the exact original audio file");
    impl_->publish_object(source->metadata(), *source, true);
}


// HISTORY-001 checkpoints and variants. See ADR-032 and, for the files, ADR-119.
namespace {

void check_version_name(const std::string& name, const char* what) {
    if (name.empty() || name.size() > max_version_name_bytes ||
        std::ranges::any_of(name, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }))
        throw Error(ErrorCode::invalid, std::string(what) + " names need 1 to 160 bytes without control characters");
}

// The history begins with one variant named Main.
VersionHistory started(HistoryStore& files) {
    auto history = files.versions();
    if (history.variants.empty()) history = {{}, {{"Main", {}}}, "Main", {}};
    return history;
}

Variant& variant_named(VersionHistory& history, const std::string& name) {
    const auto it = std::ranges::find(history.variants, name, &Variant::name);
    if (it == history.variants.end()) throw Error(ErrorCode::missing, "Variant does not exist");
    return *it;
}

} // namespace

VersionHistory ProjectStorage::versions() const {
    return impl_->history.versions();
}

// A version is music, so it holds no Solo (ADR-073).
std::string ProjectStorage::snapshot_id(const Project& project) {
    std::ostringstream document;
    write_project(document, without_solo(project));
    return text_digest(document.str());
}

std::string ProjectStorage::history_token(const VersionHistory& history, std::uint64_t epoch) {
    auto contents = variants_record(history) + std::to_string(epoch);
    for (const auto& entry : history.checkpoints) contents += entry.id;
    return text_digest(contents);
}

namespace {
// The project of a checkpoint. Its audio is not resolved.
Project stored_project(HistoryStore& files, const Checkpoint& checkpoint) {
    std::istringstream input(files.document(checkpoint.snapshot));
    return read_project(input);
}

Project with_counters(Project project, const Project& other) {
    project.next_id = other.next_id;
    project.next_source_id = other.next_source_id;
    project.next_timing_id = other.next_timing_id;
    project.next_asset_id = other.next_asset_id;
    return project;
}
} // namespace

bool ProjectStorage::holds(const std::string& id, const Project& project) const {
    auto& files = impl_->history;
    const auto history = files.versions();
    const auto found = std::ranges::find(history.checkpoints, id, &Checkpoint::id);
    if (found == history.checkpoints.end() || !files.holds_music(found->snapshot)) return false;
    const auto snapshot = snapshot_id(project);
    return found->snapshot == snapshot || snapshot_id(with_counters(stored_project(files, *found), project)) == snapshot;
}

Checkpoint ProjectStorage::checkpoint(const Project& project, const std::string& name, const std::string& author) {
    return keep_moment(project, Moment::none, name, author);
}

Checkpoint ProjectStorage::keep_moment(const Project& project, Moment why, const std::string& name, const std::string& author,
                                       const std::string& from, std::int64_t created) {
    check_version_name(name, "Checkpoint");
    if (author.size() > max_version_name_bytes) throw Error(ErrorCode::invalid, "Checkpoint author is too long");
    validate(project);
    auto& files = impl_->history;
    auto history = started(files);
    std::optional<Document> saved;
    // A moment keeps the working music, whatever the file holds. KJ need not read that again while the musician works.
    if (why == Moment::none) saved = impl_->unchanged().saved;
    std::ostringstream document;
    write_project(document, without_solo(project));
    const auto bytes = document.str();
    const auto snapshot = text_digest(bytes);
    auto& line = variant_named(history, history.current);
    const auto parent = from.empty() ? line.head : from;
    std::int64_t earliest{}; // A line stays in order, also when the clock of the computer went back.
    if (!parent.empty()) {
        const auto before = std::ranges::find(history.checkpoints, parent, &Checkpoint::id);
        if (before == history.checkpoints.end()) throw Error(ErrorCode::missing, "Checkpoint does not exist");
        earliest = before->created + 1;
        // A name goes on a state that KJ kept by itself as a checkpoint of its own.
        if ((why != Moment::none || before->moment == Moment::none) && files.holds_music(before->snapshot)) {
            if (before->snapshot == snapshot) return *before;
            // A switch of variant raises the ID counters without changing the music. That needs no new checkpoint.
            try {
                if (snapshot_id(with_counters(stored_project(files, *before), project)) == snapshot) return *before;
            } catch (const Error& error) {
                if (error.code != ErrorCode::format) throw; // The present music matters more than a damaged version.
            }
        }
    }
    if (history.checkpoints.size() - history.thinned.size() >= max_checkpoints || history.checkpoints.size() >= max_history_records)
        throw Error(ErrorCode::limit, "The version history is full");
    // Media first, then the document with its checkpoint and finally the moved head.
    if (why == Moment::none) impl_->ensure_assets(project, saved, true);
    else impl_->ensure_present(project);
    const auto now = created ? created : std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    Checkpoint result{{}, parent.empty() ? std::vector<std::string>{} : std::vector{parent}, snapshot, name, author,
                      std::max(static_cast<std::int64_t>(now), earliest), why};
    result.id = text_digest(checkpoint_record(result));
    if (from.empty()) line.head = result.id;
    if (std::ranges::find(history.checkpoints, result.id, &Checkpoint::id) == history.checkpoints.end())
        history.checkpoints.push_back(result);
    files.add_checkpoint(result.id, bytes, history);
    return result;
}

Project ProjectStorage::open_version(const std::string& id) const {
    if (!valid_version_id(id)) throw Error(ErrorCode::invalid, "Invalid checkpoint ID");
    auto& files = impl_->history;
    const auto history = files.versions();
    const auto found = std::ranges::find(history.checkpoints, id, &Checkpoint::id);
    if (found == history.checkpoints.end()) throw Error(ErrorCode::missing, "Checkpoint does not exist");
    if (found->moment != Moment::none && !files.holds_music(found->snapshot))
        throw Error(ErrorCode::missing, "KJ kept this moment for a while. A later one stands for it now.");
    auto project = stored_project(files, *found);
    resolve_assets(project, impl_->target);
    return project;
}

void ProjectStorage::create_variant(const std::string& name, const std::string& from) {
    (void)impl_->unchanged();
    check_version_name(name, "Variant");
    auto& files = impl_->history;
    auto history = started(files);
    if (std::ranges::find(history.variants, name, &Variant::name) != history.variants.end())
        throw Error(ErrorCode::conflict, "A variant with this name already exists");
    if (history.variants.size() >= max_variants) throw Error(ErrorCode::limit, "A project can have at most 64 variants");
    auto head = from.empty() ? variant_named(history, history.current).head : from;
    if (!head.empty() && std::ranges::find(history.checkpoints, head, &Checkpoint::id) == history.checkpoints.end())
        throw Error(ErrorCode::missing, "Checkpoint does not exist");
    history.variants.push_back({name, std::move(head)});
    history.current = name;
    files.write_variants(history);
}

void ProjectStorage::select_variant(const std::string& name) {
    (void)impl_->unchanged();
    auto& files = impl_->history;
    auto history = started(files);
    variant_named(history, name);
    history.current = name;
    files.write_variants(history);
}

void ProjectStorage::rename_variant(const std::string& name, const std::string& to) {
    (void)impl_->unchanged();
    check_version_name(to, "Variant");
    auto& files = impl_->history;
    auto history = started(files);
    auto& variant = variant_named(history, name);
    if (name == to) return;
    if (std::ranges::find(history.variants, to, &Variant::name) != history.variants.end())
        throw Error(ErrorCode::conflict, "A variant with this name already exists");
    variant.name = to;
    if (history.current == name) history.current = to;
    files.write_variants(history);
}

void ProjectStorage::remove_variant(const std::string& name) {
    (void)impl_->unchanged();
    auto& files = impl_->history;
    auto history = started(files);
    variant_named(history, name);
    if (history.current == name) throw Error(ErrorCode::conflict, "Switch to another variant before removing this one");
    std::erase_if(history.variants, [&](const Variant& variant) { return variant.name == name; });
    files.write_variants(history);
}


// HISTORY-001 phase 2: undo entries beside the saved document. See ADR-032.
namespace {
// A save keeps only the steps nearest the working state.
constexpr std::size_t saved_undo_entries = 32;

std::string document_text(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}
} // namespace

void ProjectStorage::save_undo(const UndoEntries& session) {
    const auto nearest = [](const auto& list) {
        const auto skip = list.size() - std::min(list.size(), saved_undo_entries);
        return std::vector(list.begin() + static_cast<std::ptrdiff_t>(skip), list.end());
    };
    const UndoEntries entries{nearest(session.undo), nearest(session.redo)};
    const auto current = impl_->unchanged();
    if (!current.saved) throw Error(ErrorCode::missing, "Save the project before keeping its undo history");
    auto& files = impl_->history;
    // Audio that only an undo entry still uses must stay restorable.
    std::map<std::string, const AudioAsset*> media;
    for (const auto* list : {&entries.undo, &entries.redo})
        for (const auto& entry : *list)
            for (const auto& asset : entry->assets)
                if (asset.content && !std::ranges::any_of(current.saved->project.assets, [&](const AudioAsset& saved) {
                        return saved.metadata.digest == asset.metadata.digest; }))
                    media.try_emplace(asset.metadata.digest, &asset);
    for (const auto& [digest, asset] : media) impl_->publish_object(asset->metadata, *asset->content, false);
    std::vector<HistoryStore::UndoStep> steps;
    for (const auto* list : {&entries.undo, &entries.redo})
        for (const auto& entry : *list) {
            auto& digest = impl_->digests[entry.get()];
            if (digest.first.expired() || digest.first.lock() != entry)
                digest = {entry, text_digest(document_text(*entry))};
            steps.push_back({list == &entries.redo, digest.second, [entry] { return document_text(*entry); }});
        }
    std::erase_if(impl_->digests, [](const auto& item) { return item.second.first.expired(); });
    files.write_undo(text_digest(read_bytes(impl_->target, project_bytes)), steps);
}

std::optional<ProjectStorage::UndoEntries> ProjectStorage::load_undo() const {
    if (!regular_file_exists(impl_->target)) return {};
    UndoEntries result;
    const auto read = [&](bool redo, const std::string& id, std::string text) {
        std::istringstream document(std::move(text));
        auto project = read_project(document);
        resolve_assets(project, impl_->target);
        auto entry = std::make_shared<const Project>(std::move(project));
        impl_->digests[entry.get()] = {entry, id};
        (redo ? result.redo : result.undo).push_back(std::move(entry));
    };
    if (!impl_->history.read_undo(text_digest(read_bytes(impl_->target, project_bytes)), read)) return {};
    return result;
}

Project load_project(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw Error(ErrorCode::io, "Cannot open project");
    auto project = read_project(input);
    if (!project.assets.empty()) resolve_assets(project, project_target(path));
    return project;
}

void save_project(const fs::path& path, const Project& project, ProjectSaveMode mode) {
    if (mode == ProjectSaveMode::refuse_existing && publication_stamp(path))
        throw Error(ErrorCode::conflict, "Output project file already exists. Choose a new file or pass --overwrite.");
    ProjectStorage(path).save(project, ProjectStorage::OlderFile::refuse,
        mode == ProjectSaveMode::refuse_existing ? ProjectStorage::ExistingFile::refuse : ProjectStorage::ExistingFile::replace);
}

} // namespace kj
