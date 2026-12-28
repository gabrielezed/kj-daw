#include "storage_files.hpp"

#include <kj/asset_media.hpp>
#include <kj/autosave.hpp>
#include <kj/persistence.hpp>
#include <kj/project_file.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>

namespace kj {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view signature = "KJ-AUTOSAVE", extension = ".kjautosave", seal = "sha256 ";
constexpr std::size_t header_bytes = 256 * 1024, seal_bytes = 7 + 64 + 1;

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

fs::path from_utf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

bool valid_id(std::string_view id) {
    return id.size() == 32 && std::ranges::all_of(id, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// Tells whether a project file is still the one that a copy was based on.
std::string file_mark(const fs::path& path) {
    if (path.empty()) return "-";
    std::error_code error;
    const auto bytes = fs::file_size(path, error);
    if (error) return "-";
    const auto changed = fs::last_write_time(path, error);
    return error ? "-" : std::to_string(bytes) + ':' + std::to_string(changed.time_since_epoch().count());
}

// A copy that is intact. The stream stands at the project document.
struct Copy {
    AutosaveInfo info;
    std::istringstream document;
};

Copy read_copy(const fs::path& path, const std::string& id) {
    const auto damaged = [] { return Error(ErrorCode::format, "The recovery copy is damaged"); };
    const auto bytes = read_local_file(path, max_project_bytes + header_bytes);
    if (bytes.size() <= seal_bytes) throw damaged();
    std::string text(bytes.begin(), bytes.end());
    const auto end = text.size() - seal_bytes;
    if (text.substr(end) != std::string(seal) + sha256({bytes.data(), end}) + "\n") throw damaged();
    text.resize(end);
    Copy result{{id, {}, {}, {}}, std::istringstream(std::move(text))};
    auto& in = result.document;
    in.imbue(std::locale::classic());
    std::string word, project, mark, access;
    unsigned version{};
    if (!(in >> word >> version) || word != signature) throw damaged();
    if (version != 1) throw Error(ErrorCode::version, "A newer KJ wrote this recovery copy");
    const auto field = [&](const char* name) -> std::istream& {
        if (!(in >> word) || word != name) throw damaged();
        return in;
    };
    field("created") >> result.info.created;
    field("name") >> std::quoted(result.info.source.name);
    field("project") >> std::quoted(project);
    field("mark") >> mark;
    field("access") >> access;
    if (!(in >> word) || word != "document" || in.get() != '\n') throw damaged();
    result.info.source.project = from_utf8(project);
    result.info.source.writable = access == "write";
    result.info.project_changed = !project.empty() && (mark == "-" || file_mark(result.info.source.project) != mark);
    return result;
}

// Newest first. The names are numbers of a fixed width.
std::vector<fs::path> copies_in(const fs::path& folder) {
    std::vector<fs::path> result;
    for (const auto& entry : fs::directory_iterator(folder)) {
        const auto name = utf8(entry.path().stem());
        if (entry.path().extension() == extension && name.size() == 12 && name.find_first_not_of("0123456789") == name.npos)
            result.push_back(entry.path());
    }
    std::ranges::sort(result, std::ranges::greater{});
    return result;
}

std::uint64_t folder_bytes(const fs::path& folder) {
    std::uint64_t total{};
    for (const auto& entry : fs::recursive_directory_iterator(folder))
        if (entry.is_regular_file()) total += entry.file_size();
    return total;
}

std::string random_id() {
    std::random_device random;
    std::string id;
    while (id.size() < 32) {
        auto bits = random();
        for (int i = 0; i < 8; ++i, bits >>= 4) id += "0123456789abcdef"[bits & 15];
    }
    return id;
}

void require_root(const fs::path& root) {
    if (root.empty()) throw Error(ErrorCode::io, "The folder of the user's application data is unknown");
}

void check_stop(const std::stop_token& stop) {
    if (stop.stop_requested()) throw Error(ErrorCode::conflict, "The recovery copy was abandoned");
}

[[noreturn]] void file_failure(const fs::filesystem_error& error) {
    throw Error(ErrorCode::io, "Cannot use the recovery folder: " + error.code().message());
}

} // namespace

struct AutosaveSession::Impl {
    Impl(const fs::path& root, std::string name) : id(std::move(name)), folder(root / id), assets(folder / "assets") {
        validate_recovery_directory(folder);
        try { lock.emplace(folder / "writer"); }
        catch (const Error& error) {
            if (error.code != ErrorCode::conflict) throw;
            throw Error(ErrorCode::conflict, "Another KJ is using this recovery copy");
        }
        if (const auto copies = copies_in(folder); !copies.empty())
            sequence = std::stoull(copies.front().stem().string());
    }

    // Moves complete bytes into place, so that a reader never sees part of a file.
    void put(const fs::path& target, std::span<const std::uint8_t> bytes) const {
        const auto staged = folder / "staged.tmp";
        fs::remove(staged);
        try {
            write_new_local_file(staged, bytes);
            flush_project_file(staged);
            publish_project_file(staged, target, false);
            flush_project_directory(target.parent_path());
        } catch (...) {
            std::error_code ignored;
            fs::remove(staged, ignored);
            throw;
        }
    }

    void put_audio(const Project& project, const AutosaveSource& source, const std::stop_token& stop) const {
        const auto beside = source.project.empty() ? fs::path{} : asset_directory(source.project);
        std::set<std::string_view> done;
        for (const auto& asset : project.assets) {
            const auto& media = asset.metadata;
            if (!asset.content || !done.insert(media.digest).second) continue;
            const auto stored = [&](const fs::path& directory) {
                std::error_code error;
                return !directory.empty() && fs::file_size(directory / media.digest, error) == media.bytes && !error;
            };
            if (stored(assets) || stored(beside)) continue;
            check_stop(stop);
            fs::create_directory(assets);
            validate_recovery_directory(assets);
            fs::remove(assets / media.digest); // Only an object of the wrong length can be here.
            put(assets / media.digest, asset.content->encoded());
        }
    }

    std::string id;
    fs::path folder, assets;
    std::optional<ProjectWriterLock> lock;
    std::uint64_t sequence{};
};

AutosaveSession::AutosaveSession(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AutosaveSession::AutosaveSession(AutosaveSession&&) noexcept = default;
AutosaveSession& AutosaveSession::operator=(AutosaveSession&&) noexcept = default;
AutosaveSession::~AutosaveSession() = default;
const std::string& AutosaveSession::id() const { return impl_->id; }

AutosaveSession AutosaveSession::create(const fs::path& root) try {
    require_root(root);
    fs::create_directories(root);
    const auto id = random_id();
    if (!fs::create_directory(root / id)) throw Error(ErrorCode::conflict, "The recovery folder exists already");
    return AutosaveSession(std::make_unique<Impl>(root, id));
} catch (const fs::filesystem_error& error) { file_failure(error); }

AutosaveSession AutosaveSession::open(const fs::path& root, const std::string& id) try {
    require_root(root);
    if (!valid_id(id)) throw Error(ErrorCode::invalid, "Invalid recovery copy ID");
    if (!fs::is_directory(root / id)) throw Error(ErrorCode::missing, "This recovery copy no longer exists");
    return AutosaveSession(std::make_unique<Impl>(root, id));
} catch (const fs::filesystem_error& error) { file_failure(error); }

void AutosaveSession::write(const Project& project, const AutosaveSource& source, std::stop_token stop) try {
    auto& store = *impl_;
    validate(project);
    // Audio first: a copy names only audio that is already stored.
    store.put_audio(project, source, stop);
    check_stop(stop);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
    out << signature << " 1\ncreated " << now.count() << "\nname " << std::quoted(source.name)
        << "\nproject " << std::quoted(utf8(source.project)) << "\nmark " << file_mark(source.project)
        << "\naccess " << (source.writable ? "write" : "read") << "\ndocument\n";
    write_project(out, project);
    auto text = std::move(out).str();
    const auto digest = sha256({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    text.append(seal).append(digest).append("\n");
    check_stop(stop);
    auto name = std::to_string(store.sequence + 1);
    name.insert(0, 12 - std::min<std::size_t>(12, name.size()), '0');
    store.put(store.folder / (name + std::string(extension)), {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    ++store.sequence;
    const auto copies = copies_in(store.folder);
    std::error_code ignored; // An old copy that cannot be removed now goes with the next one.
    for (auto i = kept_autosave_copies; i < copies.size(); ++i) fs::remove(copies[i], ignored);
} catch (const fs::filesystem_error& error) { file_failure(error); }

AutosaveSession::Recovered AutosaveSession::load() const try {
    std::optional<Error> problem;
    for (const auto& path : copies_in(impl_->folder)) {
        try {
            auto copy = read_copy(path, impl_->id);
            auto project = read_project(copy.document);
            std::vector folders{impl_->assets};
            if (!copy.info.source.project.empty()) folders.push_back(asset_directory(copy.info.source.project));
            resolve_assets(project, folders);
            return {std::move(project), std::move(copy.info)};
        } catch (const Error& error) {
            if (!problem) problem.emplace(error);
        }
    }
    if (problem) throw *problem;
    throw Error(ErrorCode::missing, "This recovery copy no longer exists");
} catch (const fs::filesystem_error& error) { file_failure(error); }

void AutosaveSession::discard() try {
    const auto store = std::move(impl_);
    // Without its copies the folder offers nothing, even if the rest cannot be removed.
    for (const auto& copy : copies_in(store->folder)) fs::remove(copy);
    store->lock.reset();
    std::error_code ignored;
    fs::remove_all(store->folder, ignored);
} catch (const fs::filesystem_error& error) { file_failure(error); }

namespace {
// Visits every document that no running KJ holds, while holding it.
template<class Visit>
void visit_autosaves(const fs::path& root, const Visit& visit) {
    std::error_code error;
    if (root.empty() || !fs::is_directory(root, error)) return;
    std::vector<std::string> ids;
    for (const auto& entry : fs::directory_iterator(root)) {
        const auto name = utf8(entry.path().filename());
        if (valid_id(name)) ids.push_back(name);
    }
    for (const auto& id : ids) {
        try { visit(AutosaveSession::open(root, id), root / id); }
        catch (const std::exception&) {} // One unusable folder must not hide the others.
    }
}

std::optional<AutosaveInfo> newest_copy(const fs::path& folder, const std::string& id) {
    for (const auto& path : copies_in(folder)) {
        try { return read_copy(path, id).info; }
        catch (const Error&) {}
    }
    return {};
}
} // namespace

std::vector<AutosaveInfo> list_autosaves(const fs::path& root) try {
    std::vector<AutosaveInfo> result;
    visit_autosaves(root, [&](const AutosaveSession& session, const fs::path& folder) {
        if (auto info = newest_copy(folder, session.id())) result.push_back(std::move(*info));
    });
    std::ranges::sort(result, std::ranges::greater{}, &AutosaveInfo::created);
    return result;
} catch (const fs::filesystem_error& error) { file_failure(error); }

void prune_autosaves(const fs::path& root) try {
    struct Document { std::string id; fs::file_time_type changed; std::uint64_t bytes; };
    std::vector<Document> documents;
    visit_autosaves(root, [&](AutosaveSession session, const fs::path& folder) {
        const auto copies = copies_in(folder);
        if (!copies.empty()) {
            documents.push_back({session.id(), fs::last_write_time(copies.front()), folder_bytes(folder)});
        } else if (fs::last_write_time(folder) < fs::file_time_type::clock::now() - std::chrono::hours(1)) {
            session.discard(); // Left before its first copy. A new one may belong to a KJ that has not locked it yet.
        }
    });
    std::ranges::sort(documents, std::ranges::greater{}, &Document::changed);
    std::uint64_t total{};
    for (std::size_t i = 0; i < documents.size(); ++i) {
        total += documents[i].bytes;
        if (i == 0 || (i < kept_autosaved_documents && total <= kept_autosave_bytes)) continue;
        try { AutosaveSession::open(root, documents[i].id).discard(); }
        catch (const Error&) {} // Taken by another KJ, or not removable now.
    }
} catch (const fs::filesystem_error& error) { file_failure(error); }

void copy_autosave(const fs::path& root, const std::string& id, const fs::path& destination) {
    const auto recovered = AutosaveSession::open(root, id).load();
    ProjectStorage storage(destination);
    const auto existing = storage.open();
    if (existing.saved || existing.candidate)
        throw Error(ErrorCode::conflict, "Choose a new file for the recovered project");
    storage.save(recovered.project);
}

fs::path default_autosave_folder() { return user_folder("KJ_AUTOSAVES", "Autosave", true); }
fs::path default_recordings_folder() { return user_folder("KJ_RECORDINGS", "Recordings", true); }

} // namespace kj
