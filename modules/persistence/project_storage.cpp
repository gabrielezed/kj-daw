#include <kj/persistence.hpp>

#include <kj/asset_media.hpp>
#include <kj/project_file.hpp>
#include <kj/records.hpp>

#include <array>
#include <charconv>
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

namespace {

constexpr auto project_bytes = (2 * max_entities + 2 * max_timing_points + max_audio_assets + 4)
    * (max_record_bytes + 1);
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

fs::path asset_directory(fs::path project) {
    project += ".kj-assets";
    return project;
}

void resolve_assets(Project& project, const fs::path& target) {
    const auto directory = asset_directory(target);
    std::map<std::string_view, std::pair<std::shared_ptr<const AudioAssetContent>, AssetAvailability>> results;
    for (auto& asset : project.assets) {
        const auto [entry, first] = results.try_emplace(asset.metadata.digest);
        auto& [content, issue] = entry->second;
        if (first) {
            try {
                content = AssetMedia::load(directory / asset.metadata.digest, asset.metadata);
                issue = AssetAvailability::available;
            } catch (const Error& error) {
                issue = error.code == ErrorCode::missing ? AssetAvailability::missing :
                        error.code == ErrorCode::limit ? AssetAvailability::resource_limit : AssetAvailability::corrupt;
            }
        }
        asset.content = content;
        asset.issue = issue;
    }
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

void ProjectStorage::save(const Project& project) {
    auto& store = *impl_;
    validate(project);
    const auto current = store.unchanged();
    if (current.saved && current.saved->format < project_format_version)
        throw Error(ErrorCode::version, "Save to a new project file to preserve the original format");
    if (current.candidate || current.confirmed)
        throw Error(ErrorCode::conflict, "Resolve the interrupted save before saving to this project.");
    if (current.interrupted) store.clean();
    store.ensure_assets(project, current.saved, true);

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
