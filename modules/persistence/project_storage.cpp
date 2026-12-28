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
#ifdef KJ_PERSISTENCE_TEST
void storage_checkpoint(std::string_view);
#else
static void storage_checkpoint(std::string_view) noexcept {}
#endif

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
          candidate(folder / "candidate"), media_stage(folder / "asset.tmp") {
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

    void publish(const std::string& expected) {
        storage_checkpoint("before-publication");
        const auto current = inspect();
        if (digest_of(current.saved) != base || digest_of(current.candidate) != expected)
            throw Error(ErrorCode::conflict, "Publication inputs changed. Recovery files were preserved.");
        ensure_assets(current.candidate->project, current.saved, false);
        try {
            publish_project_file(candidate, target, base != "-");
            storage_checkpoint("after-publication");
            flush_project_directory(folder);
            flush_project_directory(target.parent_path());
            if (!inspect().confirmed) inconsistent();
            storage_checkpoint("publication-confirmed");
        } catch (const std::exception& error) {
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
            throw Error(ErrorCode::io, message + std::string(error.what()));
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

void ProjectStorage::save(const Project& project, OlderFile older) {
    auto& store = *impl_;
    validate(project);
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
    store.publish(checked->digest);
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


// HISTORY-001 checkpoints and variants. See ADR-032.
namespace {

constexpr std::size_t checkpoint_bytes = 2048;
constexpr std::size_t variants_bytes = (max_variants + 3) * 512;

std::string text_digest(std::string_view bytes) {
    return sha256({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
}

bool valid_version_id(std::string_view value) {
    return value.size() == 64 && std::ranges::all_of(value, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

void check_version_name(const std::string& name, const char* what) {
    if (name.empty() || name.size() > max_version_name_bytes ||
        std::ranges::any_of(name, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }))
        throw Error(ErrorCode::invalid, std::string(what) + " names need 1 to 160 bytes without control characters");
}

[[noreturn]] void damaged_history() {
    throw Error(ErrorCode::format, "The version history is damaged. Its files were preserved.");
}

struct HistoryFiles {
    fs::path folder, objects, checkpoints, variants, staging;

    explicit HistoryFiles(fs::path target) {
        folder = std::move(target);
        folder += ".kj-history";
        objects = folder / "objects";
        checkpoints = folder / "checkpoints";
        variants = folder / "variants";
        staging = folder / "record.tmp";
    }
    bool exists() const { return fs::is_directory(folder); }
    void create() const {
        for (const auto& directory : {folder, objects, checkpoints}) {
            fs::create_directory(directory);
            validate_recovery_directory(directory);
        }
        remove_record(staging);
    }
    // Writes through a flushed staging file and a same-volume move.
    void put(const fs::path& file, std::string_view bytes, bool replace) const {
        remove_record(staging);
        try {
            write_new_local_file(staging, {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
            flush_project_file(staging);
            publish_project_file(staging, file, replace);
            flush_project_directory(file.parent_path());
            flush_project_directory(folder);
        } catch (...) {
            remove_record(staging);
            throw;
        }
    }
    std::string get(const fs::path& file, std::size_t limit) const {
        if (!regular_file_exists(file)) damaged_history();
        const auto bytes = read_local_file(file, limit);
        return {bytes.begin(), bytes.end()};
    }
};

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

std::string variants_record(const VersionHistory& history) {
    std::ostringstream out;
    out << "KJ-VARIANTS 1\ncurrent " << std::quoted(history.current) << '\n';
    for (const auto& variant : history.variants)
        out << "variant " << std::quoted(variant.name) << ' ' << (variant.head.empty() ? "-" : variant.head) << '\n';
    auto body = out.str();
    return body + "check " + text_digest(body) + '\n';
}

VersionHistory read_history(const HistoryFiles& files) {
    VersionHistory history;
    if (!files.exists()) return history;
    validate_recovery_directory(files.folder);
    validate_recovery_directory(files.checkpoints);
    std::map<std::string, Checkpoint> found;
    for (const auto& entry : fs::directory_iterator(files.checkpoints)) {
        const auto id = entry.path().filename().string();
        if (!valid_version_id(id)) damaged_history();
        if (found.size() == max_checkpoints) throw Error(ErrorCode::limit, "The version history has too many checkpoints");
        found.emplace(id, parse_checkpoint(id, files.get(entry.path(), checkpoint_bytes)));
    }
    for (auto& [id, checkpoint] : found) {
        for (const auto& parent : checkpoint.parents) if (!found.contains(parent)) damaged_history();
        history.checkpoints.push_back(std::move(checkpoint));
    }
    std::ranges::sort(history.checkpoints, [](const Checkpoint& a, const Checkpoint& b) {
        return std::tie(a.created, a.id) < std::tie(b.created, b.id);
    });
    if (!regular_file_exists(files.variants)) {
        if (!history.checkpoints.empty()) damaged_history();
        return history;
    }
    const auto bytes = files.get(files.variants, variants_bytes);
    const auto check = bytes.rfind("check ");
    if (check == bytes.npos || bytes.substr(check) != "check " + text_digest(bytes.substr(0, check)) + "\n") damaged_history();
    std::istringstream input(bytes.substr(0, check));
    std::string line;
    try {
        if (!read_record(input, line) || line != "KJ-VARIANTS 1" || !read_record(input, line)) damaged_history();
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

void write_variants(const HistoryFiles& files, const VersionHistory& history) {
    files.create();
    const auto bytes = variants_record(history);
    try {
        files.put(files.variants, bytes, regular_file_exists(files.variants));
    } catch (...) {
        // A directory flush can fail after the atomic move. Keep the workspace aligned with a confirmed publication.
        if (!regular_file_exists(files.variants) || files.get(files.variants, variants_bytes) != bytes) throw;
    }
}

// The history begins with one variant named Main.
VersionHistory started(const HistoryFiles& files) {
    auto history = read_history(files);
    if (history.variants.empty()) history = {{}, {{"Main", {}}}, "Main"};
    return history;
}

Variant& variant_named(VersionHistory& history, const std::string& name) {
    const auto it = std::ranges::find(history.variants, name, &Variant::name);
    if (it == history.variants.end()) throw Error(ErrorCode::missing, "Variant does not exist");
    return *it;
}

} // namespace

VersionHistory ProjectStorage::versions() const {
    return read_history(HistoryFiles(impl_->target));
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
// The document of a checkpoint. Its audio is not resolved.
Project stored_project(const HistoryFiles& files, const Checkpoint& checkpoint) {
    validate_recovery_directory(files.objects);
    const auto bytes = files.get(files.objects / checkpoint.snapshot, project_bytes);
    if (text_digest(bytes) != checkpoint.snapshot) damaged_history();
    std::istringstream input(bytes);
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
    const HistoryFiles files(impl_->target);
    const auto history = read_history(files);
    const auto found = std::ranges::find(history.checkpoints, id, &Checkpoint::id);
    if (found == history.checkpoints.end()) return false;
    const auto snapshot = snapshot_id(project);
    return found->snapshot == snapshot || snapshot_id(with_counters(stored_project(files, *found), project)) == snapshot;
}

Checkpoint ProjectStorage::checkpoint(const Project& project, const std::string& name, const std::string& author) {
    check_version_name(name, "Checkpoint");
    if (author.size() > max_version_name_bytes) throw Error(ErrorCode::invalid, "Checkpoint author is too long");
    validate(project);
    const HistoryFiles files(impl_->target);
    auto history = started(files);
    const auto current = impl_->unchanged();
    std::ostringstream document;
    write_project(document, without_solo(project));
    const auto bytes = document.str();
    const auto snapshot = text_digest(bytes);
    auto& line = variant_named(history, history.current);
    if (!line.head.empty()) {
        const auto head = std::ranges::find(history.checkpoints, line.head, &Checkpoint::id);
        if (head->snapshot == snapshot) return *head;
        // A switch of variant raises the ID counters without changing the music. That needs no new checkpoint.
        if (regular_file_exists(files.objects / head->snapshot) &&
            snapshot_id(with_counters(stored_project(files, *head), project)) == snapshot) return *head;
    }
    if (history.checkpoints.size() >= max_checkpoints) throw Error(ErrorCode::limit, "The version history is full");
    // Media first, then the document, the checkpoint and finally the moved head.
    impl_->ensure_assets(project, current.saved, true);
    files.create();
    const auto object = files.objects / snapshot;
    if (!regular_file_exists(object)) files.put(object, bytes, false);
    else if (text_digest(files.get(object, project_bytes)) != snapshot) damaged_history();
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    Checkpoint result{{}, line.head.empty() ? std::vector<std::string>{} : std::vector{line.head}, snapshot, name, author,
                      static_cast<std::int64_t>(now)};
    const auto record = checkpoint_record(result);
    result.id = text_digest(record);
    const auto path = files.checkpoints / result.id;
    const bool created = !regular_file_exists(path);
    line.head = result.id;
    try {
        if (created) files.put(path, record, false);
        storage_checkpoint("history-before-head");
        write_variants(files, history);
    } catch (...) {
        // A failed head move must not expose an orphan in versions(), even on the first checkpoint.
        if (created) remove_record(path);
        throw;
    }
    return result;
}

Project ProjectStorage::open_version(const std::string& id) const {
    if (!valid_version_id(id)) throw Error(ErrorCode::invalid, "Invalid checkpoint ID");
    const HistoryFiles files(impl_->target);
    const auto history = read_history(files);
    const auto found = std::ranges::find(history.checkpoints, id, &Checkpoint::id);
    if (found == history.checkpoints.end()) throw Error(ErrorCode::missing, "Checkpoint does not exist");
    auto project = stored_project(files, *found);
    resolve_assets(project, impl_->target);
    return project;
}

void ProjectStorage::create_variant(const std::string& name, const std::string& from) {
    (void)impl_->unchanged();
    check_version_name(name, "Variant");
    const HistoryFiles files(impl_->target);
    auto history = started(files);
    if (std::ranges::find(history.variants, name, &Variant::name) != history.variants.end())
        throw Error(ErrorCode::conflict, "A variant with this name already exists");
    if (history.variants.size() >= max_variants) throw Error(ErrorCode::limit, "A project can have at most 64 variants");
    auto head = from.empty() ? variant_named(history, history.current).head : from;
    if (!head.empty() && std::ranges::find(history.checkpoints, head, &Checkpoint::id) == history.checkpoints.end())
        throw Error(ErrorCode::missing, "Checkpoint does not exist");
    history.variants.push_back({name, std::move(head)});
    history.current = name;
    write_variants(files, history);
}

void ProjectStorage::select_variant(const std::string& name) {
    (void)impl_->unchanged();
    const HistoryFiles files(impl_->target);
    auto history = started(files);
    variant_named(history, name);
    history.current = name;
    write_variants(files, history);
}

void ProjectStorage::rename_variant(const std::string& name, const std::string& to) {
    (void)impl_->unchanged();
    check_version_name(to, "Variant");
    const HistoryFiles files(impl_->target);
    auto history = started(files);
    auto& variant = variant_named(history, name);
    if (name == to) return;
    if (std::ranges::find(history.variants, to, &Variant::name) != history.variants.end())
        throw Error(ErrorCode::conflict, "A variant with this name already exists");
    variant.name = to;
    if (history.current == name) history.current = to;
    write_variants(files, history);
}

void ProjectStorage::remove_variant(const std::string& name) {
    (void)impl_->unchanged();
    const HistoryFiles files(impl_->target);
    auto history = started(files);
    variant_named(history, name);
    if (history.current == name) throw Error(ErrorCode::conflict, "Switch to another variant before removing this one");
    std::erase_if(history.variants, [&](const Variant& variant) { return variant.name == name; });
    write_variants(files, history);
}


// HISTORY-001 phase 2: undo entries beside the saved document. See ADR-032.
namespace {
constexpr std::size_t undo_record_bytes = 160 * 1024;
constexpr std::size_t max_undo_entries = 64;
// Each entry is a complete document, so a save keeps only the steps nearest the working state.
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
    const HistoryFiles files(impl_->target);
    files.create();
    // Audio that only an undo entry still uses must stay restorable.
    std::map<std::string, const AudioAsset*> media;
    for (const auto* list : {&entries.undo, &entries.redo})
        for (const auto& entry : *list)
            for (const auto& asset : entry->assets)
                if (asset.content && !std::ranges::any_of(current.saved->project.assets, [&](const AudioAsset& saved) {
                        return saved.metadata.digest == asset.metadata.digest; }))
                    media.try_emplace(asset.metadata.digest, &asset);
    for (const auto& [digest, asset] : media) impl_->publish_object(asset->metadata, *asset->content, false);
    std::ostringstream record;
    record << "KJ-UNDO 1\nbase " << text_digest(read_bytes(impl_->target, project_bytes)) << '\n';
    const auto store = [&](const char* kind, const std::vector<std::shared_ptr<const Project>>& list) {
        for (const auto& entry : list) {
            auto& digest = impl_->digests[entry.get()];
            if (digest.first.expired() || digest.first.lock() != entry)
                digest = {entry, text_digest(document_text(*entry))};
            const auto object = files.objects / digest.second;
            if (!regular_file_exists(object)) files.put(object, document_text(*entry), false);
            record << kind << ' ' << digest.second << '\n';
        }
    };
    store("undo", entries.undo);
    store("redo", entries.redo);
    std::erase_if(impl_->digests, [](const auto& item) { return item.second.first.expired(); });
    auto body = record.str();
    body += "check " + text_digest(body) + '\n';
    const auto file = files.folder / "undo";
    files.put(file, body, regular_file_exists(file));
}

std::optional<ProjectStorage::UndoEntries> ProjectStorage::load_undo() const {
    const HistoryFiles files(impl_->target);
    const auto file = files.folder / "undo";
    if (!files.exists() || !regular_file_exists(file) || !regular_file_exists(impl_->target)) return {};
    const auto bytes = files.get(file, undo_record_bytes);
    const auto check = bytes.rfind("check ");
    if (check == bytes.npos || bytes.substr(check) != "check " + text_digest(bytes.substr(0, check)) + "\n") damaged_history();
    std::istringstream input(bytes.substr(0, check));
    std::string line;
    if (!read_record(input, line) || line != "KJ-UNDO 1" || !read_record(input, line)) damaged_history();
    Record base(line);
    if (base.word() != "base") damaged_history();
    // Entries belong to one saved document. A file saved elsewhere starts without them.
    if (base.word() != text_digest(read_bytes(impl_->target, project_bytes))) return {};
    UndoEntries result;
    while (read_record(input, line)) {
        Record record(line);
        const auto kind = record.word();
        const auto digest = record.word();
        record.end();
        if ((kind != "undo" && kind != "redo") || !valid_version_id(digest)) damaged_history();
        auto& list = kind == "undo" ? result.undo : result.redo;
        if (list.size() == max_undo_entries) damaged_history();
        const auto text = files.get(files.objects / digest, project_bytes);
        if (text_digest(text) != digest) damaged_history();
        std::istringstream document(text);
        auto project = read_project(document);
        resolve_assets(project, impl_->target);
        list.push_back(std::make_shared<const Project>(std::move(project)));
    }
    return result;
}

Project load_project(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw Error(ErrorCode::io, "Cannot open project");
    auto project = read_project(input);
    if (!project.assets.empty()) resolve_assets(project, project_target(path));
    return project;
}

void save_project(const fs::path& path, const Project& project) {
    ProjectStorage(path).save(project);
}

} // namespace kj
