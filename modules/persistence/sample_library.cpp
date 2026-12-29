#include "library_tags.hpp"
#include "storage_files.hpp"

#include <kj/atomic_file.hpp>
#include <kj/output_name.hpp>
#include <kj/project_file.hpp>
#include <kj/sample_library.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <ostream>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace kj {
namespace fs = std::filesystem;
namespace {

using State = LibraryFolder::State;
constexpr std::string_view seal = "sha256 ", folder_signature = "KJ-LIBRARY-FOLDERS 1", index_signature = "KJ-LIBRARY-INDEX 1",
                           analysis_signature = "KJ-LIBRARY-ANALYSIS 1", correction_signature = "KJ-LIBRARY-TAGS 1";
constexpr std::size_t max_folder_list_bytes = 1024 * 1024, max_index_bytes = 128 * 1024 * 1024,
                      max_correction_bytes = 64 * 1024 * 1024;
constexpr unsigned max_depth = 32;
constexpr std::size_t saved_every = 2000; // Files read between two copies of the index, so that a closed KJ loses little.
constexpr double silent = -1000; // Stands for no peak.
constexpr std::size_t analysis_saved_every = 200;
constexpr std::string_view missing_folder = "Not found. It may be renamed, moved or on a disconnected drive";

std::string text_of(const fs::path& path) {
    const auto text = path.generic_u8string();
    return {text.begin(), text.end()};
}
fs::path path_of(std::string_view text) { return fs::path(std::u8string(text.begin(), text.end())); }

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& ch : result) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
    return result;
}

bool audio_name(const fs::path& path) {
    constexpr std::array<std::string_view, 7> known{".wav", ".wave", ".flac", ".mp3", ".ogg", ".aif", ".aiff"};
    return std::ranges::find(known, lower(text_of(path.extension()))) != known.end();
}

// Lines, JSON replies and dialogs carry these names, so each part must be readable text.
bool plain(const fs::path& relative) {
    return std::ranges::all_of(relative, [](const fs::path& part) { return valid_name(text_of(part)); });
}

// Whether `path` is `folder` or lies inside it. Both are canonical.
bool inside(const fs::path& path, const fs::path& folder) {
    return std::ranges::mismatch(path, folder).in2 == folder.end();
}

std::string counted(std::size_t count, const char* one, const char* many) {
    return std::to_string(count) + " " + (count == 1 ? one : many);
}

void write_sealed(const fs::path& path, std::string text) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error) throw Error(ErrorCode::io, "Cannot create the folder of the sample library: " + error.message());
    const auto digest = sha256({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    text.append(seal).append(digest).append("\n");
    AtomicFile file(OutputDestination(path), true, text.size());
    file.stream().write(text.data(), static_cast<std::streamsize>(text.size()));
    file.seal();
    file.publish();
}

// The lines after the signature. Throws `missing` without a file and `format` for a damaged one.
std::istringstream read_sealed(const fs::path& path, std::string_view signature, std::size_t limit) {
    const auto bytes = read_local_file(path, limit);
    const auto tail = seal.size() + 65;
    const auto size = bytes.size() < tail ? 0 : bytes.size() - tail;
    if (!size || std::string(bytes.begin() + static_cast<std::ptrdiff_t>(size), bytes.end()) !=
                     std::string(seal) + sha256({bytes.data(), size}) + "\n")
        throw Error(ErrorCode::format, "The file is damaged");
    std::istringstream stream(std::string(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size)));
    stream.imbue(std::locale::classic());
    std::string line;
    if (!std::getline(stream, line) || line != signature) throw Error(ErrorCode::version, "Another KJ wrote this file");
    return stream;
}

fs::path canonical_folder(const fs::path& path) {
    std::error_code error;
    if (!fs::is_directory(path, error)) throw Error(ErrorCode::missing, "This folder does not exist");
    auto result = fs::canonical(path, error);
    if (error) throw Error(ErrorCode::io, "Cannot open this folder: " + error.message());
    if (!on_local_drive(result)) throw Error(ErrorCode::invalid, "Sample folders must be on a local drive");
    return result;
}

std::string sound_name(const std::string& relative) {
    auto name = file_name_part(text_of(path_of(relative).stem()), 160);
    return valid_name(name) ? name : "Sound";
}

} // namespace

SampleLibrary::SampleLibrary(fs::path own, fs::path data)
    : own_(own.empty() ? own : fs::weakly_canonical(fs::absolute(own))), data_(data.empty() ? data : fs::weakly_canonical(fs::absolute(data))) {
    use_folders(read_folder_list());
}

SampleLibrary::~SampleLibrary() { stop(); }

void SampleLibrary::use_formats(Formats formats) {
    const std::scoped_lock guard(lock_);
    formats_ = std::move(formats);
}

std::vector<fs::path> SampleLibrary::read_folder_list() const {
    std::vector<fs::path> result;
    if (data_.empty()) return result;
    try {
        auto stream = read_sealed(data_ / "folders", folder_signature, max_folder_list_bytes);
        for (std::string line; std::getline(stream, line);) {
            std::istringstream record(line);
            std::string word, path;
            if (record >> word >> std::quoted(path) && word == "folder" && result.size() < max_library_folders) result.push_back(path_of(path));
        }
    } catch (const Error&) {} // No list yet, or one that nobody can read. The files of the musician are untouched.
    return result;
}

void SampleLibrary::use_folders(const std::vector<fs::path>& added) {
    const std::scoped_lock guard(lock_);
    std::vector<Root> roots;
    const auto keep = [&](const fs::path& path) {
        const auto known = std::ranges::find(roots_, path, &Root::path);
        roots.push_back(known == roots_.end() ? Root{path} : *known);
    };
    keep(own_);
    for (const auto& path : added) keep(path);
    roots_ = std::move(roots);
    std::set<std::string> kept;
    for (const auto& root : roots_) kept.insert(text_of(root.path));
    std::erase_if(files_, [&](const auto& item) { return !kept.contains(item.second.root); });
    ++changes_;
}

void SampleLibrary::edit_folders(const std::function<void(std::vector<fs::path>&)>& edit) {
    const std::scoped_lock editing(edit_lock_);
    if (data_.empty()) throw Error(ErrorCode::io, "The folder of the user's application data is unknown");
    auto list = read_folder_list(); // Another KJ process can have changed it.
    edit(list);
    std::ostringstream out;
    out << folder_signature << '\n';
    for (const auto& path : list) out << "folder " << std::quoted(text_of(path)) << '\n';
    {
        const std::scoped_lock writing(index_lock_); // Both files share a folder, and one write at a time holds it.
        write_sealed(data_ / "folders", std::move(out).str());
    }
    use_folders(list);
}

namespace {
void require_new(const std::vector<fs::path>& list, const fs::path& own, const fs::path& folder) {
    if (inside(folder, own)) throw Error(ErrorCode::conflict, "The library always holds this folder");
    if (std::ranges::find(list, folder) != list.end()) throw Error(ErrorCode::conflict, "The library has this folder already");
    if (text_of(folder).find_first_of("\r\n") != std::string::npos) throw Error(ErrorCode::invalid, "The name of this folder has a line break");
}
} // namespace

void SampleLibrary::add_folder(const fs::path& path) {
    const auto folder = canonical_folder(path);
    edit_folders([&](auto& list) {
        require_new(list, own_, folder);
        if (list.size() >= max_library_folders) throw Error(ErrorCode::limit, "The library holds at most 32 added folders");
        list.push_back(folder);
    });
}

void SampleLibrary::change_folder(const fs::path& from, const fs::path& to) {
    const auto folder = canonical_folder(to);
    edit_folders([&](auto& list) {
        const auto found = std::ranges::find(list, from);
        if (found == list.end()) throw Error(ErrorCode::missing, "The library has no such folder");
        if (*found == folder) return;
        require_new(list, own_, folder);
        *found = folder;
    });
}

void SampleLibrary::remove_folder(const fs::path& path) {
    // A folder that is gone can be removed too, so its path is compared as it was written.
    std::error_code ignored;
    const auto resolved = fs::weakly_canonical(fs::absolute(path, ignored), ignored);
    edit_folders([&](auto& list) {
        if (!std::erase_if(list, [&](const auto& item) { return item == path || item == resolved; }))
            throw Error(ErrorCode::missing, "The library has no such folder");
    });
}

std::vector<LibraryFolder> SampleLibrary::folders() const {
    const std::scoped_lock guard(lock_);
    return folders_locked();
}

std::vector<LibraryFolder> SampleLibrary::folders_locked() const {
    std::map<std::string, std::size_t> sounds;
    std::map<std::string, std::vector<std::string>> unreadable;
    for (const auto& [path, file] : files_) {
        if (!file.id.empty()) ++sounds[file.root];
        else if (auto& names = unreadable[file.root]; names.size() < max_unreadable_names) names.push_back(file.relative);
    }
    std::vector<LibraryFolder> result;
    std::set<std::string> names;
    for (const auto& root : roots_) {
        const bool own = &root == &roots_.front();
        auto base = own ? std::string(own_library_folder_name) : file_name_part(text_of(root.path.filename()), 120);
        if (!valid_name(base)) base = "Folder"; // A whole drive has no name.
        auto name = base;
        for (int number = 2; !names.insert(lower(name)).second; ++number) name = base + " " + std::to_string(number);
        result.push_back({root.path, std::move(name), own, root.state, root.problem, sounds[text_of(root.path)], std::move(unreadable[text_of(root.path)])});
    }
    return result;
}

void SampleLibrary::read_index() const {
    if (data_.empty()) return;
    read_analysis();
    refresh_corrections();
    Files files;
    try {
        auto stream = read_sealed(data_ / "index", index_signature, max_index_bytes);
        std::string line, root;
        while (std::getline(stream, line)) {
            std::istringstream record(line);
            record.imbue(std::locale::classic());
            std::string word;
            record >> word;
            if (word == "folder") {
                if (!(record >> std::quoted(root))) return;
                continue;
            }
            File file;
            file.root = root;
            SoundFacts facts;
            if (word != "file" || !(record >> file.bytes >> file.changed >> file.id >> std::quoted(file.format) >> facts.rate >> facts.channels >>
                                    facts.frames >> std::quoted(file.relative)) || (file.id != "-" && !valid_content_digest(file.id)))
                return;
            if (file.id == "-") file.id.clear();
            if (facts.rate) file.facts = facts;
            files.emplace(text_of(path_of(root) / path_of(file.relative)), std::move(file));
        }
    } catch (const Error&) { return; } // The next scan builds it again.
    const std::scoped_lock guard(lock_);
    for (const auto& [path, file] : files)
        if (std::ranges::any_of(roots_, [&](const Root& root) { return text_of(root.path) == file.root; })) files_.emplace(path, file);
    ++changes_;
}

void SampleLibrary::write_index() const {
    const std::scoped_lock writing(index_lock_);
    if (data_.empty()) return;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << index_signature << '\n';
    {
        const std::scoped_lock guard(lock_);
        std::string root;
        for (const auto& [path, file] : files_) {
            if (file.root != root) out << "folder " << std::quoted(root = file.root) << '\n';
            const auto facts = file.facts.value_or(SoundFacts{});
            out << "file " << file.bytes << ' ' << file.changed << ' ' << (file.id.empty() ? "-" : file.id) << ' ' << std::quoted(file.format) << ' '
                << facts.rate << ' ' << facts.channels << ' ' << facts.frames << ' ' << std::quoted(file.relative) << '\n';
        }
    }
    try { write_sealed(data_ / "index", std::move(out).str()); }
    catch (const Error&) {} // Only a cache: the next KJ reads the files again.
    catch (const fs::filesystem_error&) {}
}

void SampleLibrary::read_analysis() const {
    std::map<std::string, Analyzed, std::less<>> analyzed;
    try {
        auto stream = read_sealed(data_ / "analysis", analysis_signature, max_index_bytes);
        for (std::string line; std::getline(stream, line);) {
            std::istringstream record(line);
            record.imbue(std::locale::classic());
            std::string id;
            unsigned version{};
            Analyzed sound;
            double peak{};
            if (!(record >> id >> version >> peak >> std::quoted(sound.problem)) || !valid_content_digest(id)) return;
            if (version != sound_tags_version) continue;
            if (peak > silent) sound.peak_dbfs = peak;
            sound.tags = library::decode(record);
            analyzed.emplace(std::move(id), std::move(sound));
        }
    } catch (const Error&) { return; } // The sounds are analyzed again.
    const std::scoped_lock guard(lock_);
    analyzed_.merge(analyzed);
}

void SampleLibrary::write_analysis() const {
    const std::scoped_lock writing(index_lock_);
    if (data_.empty()) return;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << analysis_signature << '\n' << std::fixed << std::setprecision(2);
    {
        const std::scoped_lock guard(lock_);
        std::set<std::string_view> listed;
        for (const auto& [path, file] : files_) listed.insert(file.id);
        for (const auto& [id, sound] : analyzed_)
            if (listed.contains(id))
                out << id << ' ' << sound_tags_version << ' ' << sound.peak_dbfs.value_or(silent) << ' ' << std::quoted(sound.problem) << library::encode(sound.tags) << '\n';
    }
    try { write_sealed(data_ / "analysis", std::move(out).str()); }
    catch (const Error&) {} // Only a cache, as the index.
    catch (const fs::filesystem_error&) {}
}

SampleLibrary::Corrections SampleLibrary::read_corrections() const {
    Corrections result;
    std::error_code ignored;
    if (data_.empty() || !fs::exists(data_ / "tags", ignored)) return result;
    auto stream = read_sealed(data_ / "tags", correction_signature, max_correction_bytes);
    for (std::string line; std::getline(stream, line);) {
        std::istringstream record(line);
        std::string id, field, value;
        SoundTags checked;
        if (!(record >> id >> field >> std::quoted(value)) || !valid_content_digest(id)) throw Error(ErrorCode::format, "The file is damaged");
        library::correct(checked, field, value);
        result[id][field] = value;
    }
    return result;
}

void SampleLibrary::refresh_corrections() const {
    try {
        auto corrections = read_corrections();
        const std::scoped_lock guard(lock_);
        corrections_ = std::move(corrections);
        ++changes_;
    } catch (const Error&) {} // The next correction reports it, and the file stays for the musician to recover.
}

LibrarySound SampleLibrary::set_tag(std::string_view id, std::string_view field, std::string_view value) {
    static_cast<void>(find(id));
    SoundTags checked;
    library::correct(checked, field, value.empty() ? "none" : value);
    if (data_.empty()) throw Error(ErrorCode::io, "The folder of the user's application data is unknown");
    {
        const std::scoped_lock editing(edit_lock_);
        auto corrections = [&] {
            try { return read_corrections(); } // Another KJ process can have changed it.
            catch (const Error& error) { throw Error(error.code, std::string("Cannot read the tags that you corrected: ") + error.what()); }
        }();
        auto& fields = corrections[std::string(id)];
        if (value.empty()) fields.erase(std::string(field));
        else fields[std::string(field)] = value;
        if (fields.empty()) corrections.erase(corrections.find(id));
        std::ostringstream out;
        out << correction_signature << '\n';
        for (const auto& [sound, values] : corrections)
            for (const auto& [name, chosen] : values) out << sound << ' ' << name << ' ' << std::quoted(chosen) << '\n';
        {
            const std::scoped_lock writing(index_lock_);
            write_sealed(data_ / "tags", std::move(out).str());
        }
        const std::scoped_lock guard(lock_);
        corrections_ = std::move(corrections);
        ++changes_;
    }
    return find(id);
}

LibrarySound SampleLibrary::forget_analysis(std::string_view id) {
    static_cast<void>(find(id));
    {
        const std::scoped_lock guard(lock_);
        if (const auto known = analyzed_.find(id); known != analyzed_.end()) analyzed_.erase(known), ++changes_;
        if (std::ranges::find(first_, id) == first_.end()) first_.emplace_back(id);
    }
    return find(id);
}

std::optional<std::string> SampleLibrary::next_to_analyze(std::vector<std::string>& queue) {
    const std::scoped_lock guard(lock_);
    while (!first_.empty() || !queue.empty()) {
        auto& from = first_.empty() ? queue : first_;
        auto id = std::move(from.back());
        from.pop_back();
        progress_.waiting = queue.size() + first_.size();
        if (!analyzed_.contains(id)) return id;
    }
    return std::nullopt;
}

// Empty when the file cannot be read now, so that a later analysis tries again.
std::optional<SampleLibrary::Analyzed> SampleLibrary::analyze_sound(const std::string& id, const std::stop_token& token) const {
    Analyzed result;
    try {
        std::string name;
        {
            const std::scoped_lock guard(lock_);
            const auto file = std::ranges::find_if(files_, [&](const auto& item) { return item.second.id == id; });
            if (file == files_.end()) return std::nullopt;
            name = text_of(path_of(file->second.relative).replace_extension());
            // Known without reading a long recording.
            if (const auto& facts = file->second.facts; facts && facts->frames > std::uint64_t{sample_analysis_max_seconds} * facts->rate)
                throw Error(ErrorCode::limit, "Longer than 10 minutes, so it has no tags");
        }
        const auto content = load(id).content;
        const auto& metadata = content->metadata();
        double peak = 0;
        for (const auto value : content->samples()) peak = std::max(peak, std::abs(static_cast<double>(value)));
        if (peak > 0) result.peak_dbfs = std::max(silent + 1, 20 * std::log10(peak));
        result.tags = tag_sound({content->samples(), metadata.rate, metadata.channels, {0, metadata.frames}}, name, sample_tempo_hints(name, content->container()), token);
    } catch (const AudioCancelled&) { // KJ is closing. It is no std::exception, so the thread of the library would end the process.
        return std::nullopt;
    } catch (const Error& error) {
        if (token.stop_requested() || error.code == ErrorCode::missing || error.code == ErrorCode::io) return std::nullopt;
        result = {error.what()};
    }
    return result;
}

// `background` gives way to a scan that somebody asked for meanwhile.
void SampleLibrary::run_analysis(const std::stop_token& token, bool background) {
    std::vector<std::string> queue;
    {
        const std::scoped_lock guard(lock_);
        std::set<std::string_view> seen;
        for (const auto& [path, file] : files_)
            if (!file.id.empty() && !analyzed_.contains(file.id) && (file.format == "WAV" || formats_.convert) && seen.insert(file.id).second) queue.push_back(file.id);
        std::ranges::reverse(queue); // Taken from the end, so folder after folder.
        progress_.analyzing = true;
        progress_.waiting = queue.size();
    }
    std::size_t since_saved{};
    while (!token.stop_requested()) {
        const auto id = next_to_analyze(queue);
        if (!id) break;
        auto result = analyze_sound(*id, token);
        {
            const std::scoped_lock guard(lock_);
            if (result) {
                analyzed_.insert_or_assign(*id, std::move(*result));
                ++changes_;
            }
            if (background && again_) {
                since_saved += result ? 1 : 0;
                break;
            }
        }
        if (!result || ++since_saved < analysis_saved_every) continue;
        since_saved = 0;
        write_analysis();
    }
    if (since_saved) write_analysis();
    const std::scoped_lock guard(lock_);
    progress_.analyzing = false;
    ++changes_; // Whoever shows the progress learns that it ended.
}

void SampleLibrary::analyze(std::stop_token token) {
    std::call_once(index_read_, [this] { read_index(); });
    const std::scoped_lock analyzing(analysis_lock_);
    run_analysis(token, false);
}

void SampleLibrary::scan(std::stop_token token) {
    const std::scoped_lock scanning(scan_lock_);
    run_scan(std::move(token));
}

void SampleLibrary::start_scan() {
    const std::scoped_lock guard(lock_);
    again_ = true;
    if (working_) {
        progress_.running = true;
        return;
    }
    working_ = true;
    progress_ = {true, 0};
    worker_ = std::jthread([this](std::stop_token token) {
        for (;;) {
            try {
                scan(token);
                const std::scoped_lock analyzing(analysis_lock_);
                run_analysis(token, true);
            } catch (const std::exception&) { // Out of memory, or a folder that vanished while it was read.
                const std::scoped_lock ending(lock_);
                again_ = false;
            }
            const std::scoped_lock ending(lock_);
            if (again_ && !token.stop_requested()) continue;
            working_ = progress_.running = progress_.analyzing = false;
            return;
        }
    });
}

void SampleLibrary::stop() {
    std::jthread worker;
    {
        const std::scoped_lock guard(lock_);
        again_ = false;
        worker = std::move(worker_);
    }
    if (worker.joinable()) {
        worker.request_stop();
        worker.join();
    }
}

SampleLibrary::Progress SampleLibrary::progress() const {
    const std::scoped_lock guard(lock_);
    return progress_;
}

void SampleLibrary::run_scan(std::stop_token token) {
    std::call_once(index_read_, [this] { read_index(); });
    for (;;) {
        use_folders(read_folder_list());
        refresh_corrections();
        std::vector<fs::path> paths;
        std::uint64_t number{};
        {
            const std::scoped_lock guard(lock_);
            again_ = false;
            progress_.running = true;
            progress_.read = 0;
            number = ++scan_number_;
            for (const auto& root : roots_) paths.push_back(root.path);
        }
        for (const auto& path : paths) if (!path.empty()) scan_root(path, number, paths, token);
        write_index();
        const std::scoped_lock guard(lock_);
        if (again_ && !token.stop_requested()) continue;
        progress_.running = false;
        return;
    }
}

void SampleLibrary::settle(const std::string& root, State state, std::string problem, std::uint64_t number, bool complete) {
    const std::scoped_lock guard(lock_);
    if (complete) std::erase_if(files_, [&](const auto& item) { return item.second.root == root && item.second.seen < number; });
    ++changes_;
    for (auto& item : roots_)
        if (text_of(item.path) == root) {
            item.state = state;
            item.problem = std::move(problem);
        }
}

void SampleLibrary::scan_root(const fs::path& root, std::uint64_t number, const std::vector<fs::path>& others, const std::stop_token& token) {
    const auto name = text_of(root);
    const bool own = root == own_;
    std::error_code error;
    if (!fs::is_directory(root, error)) {
        // Nothing was saved yet in the folder of KJ. The sounds of another one stay listed for when its drive returns.
        settle(name, own ? State::found : State::missing, own ? "" : std::string(missing_folder), number, own);
        return;
    }
    Formats formats;
    {
        const std::scoped_lock guard(lock_);
        formats = formats_;
    }
    std::string problem;
    std::size_t unreadable{}, too_large{}, in_cloud{}, unnamed{}, closed{}, since_saved{};
    const auto visit = [&](const fs::directory_entry& entry) {
        std::error_code failed;
        const auto bytes = entry.file_size(failed);
        const auto changed = failed ? fs::file_time_type{} : entry.last_write_time(failed);
        if (failed) return void(++unreadable);
        const auto relative = entry.path().lexically_relative(root);
        if (!plain(relative)) return void(++unnamed);
        if (bytes > max_library_file_bytes) return void(++too_large);
        const auto key = text_of(entry.path());
        const auto stamp = static_cast<std::int64_t>(changed.time_since_epoch().count());
        {
            const std::scoped_lock guard(lock_);
            const auto known = files_.find(key);
            if (known != files_.end() && known->second.root == name && known->second.bytes == bytes && known->second.changed == stamp &&
                (known->second.facts || known->second.id.empty() || !formats.inspect)) {
                known->second.seen = number;
                if (known->second.id.empty()) ++unreadable;
                return;
            }
            if (known == files_.end() && files_.size() >= max_library_files) {
                problem = "Only partly searched: the library holds at most 100,000 files";
                return;
            }
        }
        if (!stored_locally(entry.path())) return void(++in_cloud);
        File file;
        file.root = name;
        file.relative = text_of(relative);
        file.bytes = bytes;
        file.changed = stamp;
        file.seen = number;
        try {
            const auto staged = StagedAudioImport::inspect(entry.path(), true, true);
            const auto content = staged.read();
            file.format = staged.info().format;
            if (file.format == "WAV") {
                const auto wave = inspect_wave(content);
                file.facts = SoundFacts{wave.rate, wave.channels, wave.frames};
                file.id = wave.digest;
            } else {
                if (formats.inspect) file.facts = formats.inspect(content);
                file.id = sha256(content);
            }
        } catch (const Error& failure) {
            ++unreadable;
            if (failure.code == ErrorCode::io || failure.code == ErrorCode::missing) return; // Perhaps in use. The next scan tries again.
            file.format.clear();
            file.id.clear();
            file.facts.reset();
        }
        {
            const std::scoped_lock guard(lock_);
            if (std::ranges::none_of(roots_, [&](const Root& item) { return item.path == root; })) return; // Removed meanwhile.
            files_.insert_or_assign(key, std::move(file));
            ++progress_.read;
        }
        if (++since_saved == saved_every) {
            since_saved = 0;
            write_index();
        }
    };
    const auto walk = [&](const auto& self, const fs::path& folder, unsigned depth) -> void {
        std::error_code failed;
        for (fs::directory_iterator entry(folder, failed), end; !failed && entry != end; entry.increment(failed)) {
            if (token.stop_requested() || !problem.empty()) return;
            std::error_code unknown;
            // Links that lead elsewhere are neither regular files nor directories here.
            const auto kind = entry->symlink_status(unknown).type();
            if (unknown) continue;
            if (kind == fs::file_type::regular) {
                if (audio_name(entry->path())) visit(*entry);
            } else if (kind == fs::file_type::directory) {
                if (own && folder == root && entry->path().filename() == "Removed") continue;
                if (std::ranges::find(others, entry->path()) != others.end()) continue; // Listed as its own folder.
                if (depth == max_depth) problem = "Only partly searched: it has more than 32 levels of folders";
                else self(self, entry->path(), depth + 1);
            }
        }
        if (failed) ++closed;
    };
    walk(walk, root, 0);
    if (token.stop_requested()) return;
    // A folder that could not be read whole keeps what an earlier scan found in it.
    const bool complete = problem.empty() && !closed && !in_cloud && fs::is_directory(root, error);
    const auto note = [&](std::size_t count, const char* one, const char* many) {
        if (count) problem += (problem.empty() ? "" : ". ") + counted(count, one, many);
    };
    note(closed, "folder could not be opened", "folders could not be opened");
    note(unreadable, "file could not be read", "files could not be read");
    note(too_large, "file is over 512 MB", "files are over 512 MB");
    note(in_cloud, "file is only in the cloud", "files are only in the cloud");
    note(unnamed, "file has a name that KJ cannot show", "files have names that KJ cannot show");
    settle(name, problem.empty() ? State::found : State::incomplete, problem, number, complete);
}

std::vector<LibrarySound> SampleLibrary::list(const LibraryFilter& filter, std::size_t* unknown) const {
    const std::scoped_lock guard(lock_);
    return list_locked(filter, {}, unknown);
}

std::vector<LibrarySound> SampleLibrary::list_locked(const LibraryFilter& filter, std::string_view id, std::size_t* unknown) const {
    std::map<std::string, LibraryFolder> folders;
    for (auto& folder : folders_locked()) folders.emplace(text_of(folder.path), folder);
    if (!filter.source.empty() && std::ranges::none_of(folders, [&](const auto& item) { return item.second.name == filter.source; }))
        throw Error(ErrorCode::missing, "The library has no folder with this name");
    const auto search = library::read_search(filter.text);

    struct Found { std::size_t copies{}; bool own{}; const File* shown{}; bool available{}; };
    std::map<std::string_view, Found> found;
    for (const auto& [path, file] : files_) {
        if (file.id.empty() || (!id.empty() && file.id != id)) continue;
        const auto& folder = folders.at(file.root);
        auto& entry = found[file.id];
        ++entry.copies;
        entry.own |= folder.own;
        if (!filter.source.empty() && folder.name != filter.source) continue;
        if (!search.words.empty()) {
            const auto name = lower(file.relative);
            if (!std::ranges::all_of(search.words, [&](const auto& word) { return name.find(word) != std::string::npos; })) continue;
        }
        const bool available = folder.state != State::missing;
        if (entry.shown && (entry.available || !available)) continue;
        entry.shown = &file;
        entry.available = available;
    }
    std::vector<LibrarySound> result, unsure;
    for (const auto& [digest, entry] : found) {
        if (!entry.shown) continue;
        const auto& file = *entry.shown;
        LibrarySound sound{file.id, sound_name(file.relative), folders.at(file.root).name, text_of(path_of(file.relative).parent_path()), file.format,
                           file.bytes, file.facts, entry.copies, entry.available, entry.own};
        if (const auto known = analyzed_.find(digest); known != analyzed_.end()) {
            const auto& [problem, peak, tags] = known->second;
            sound.tags = tags;
            sound.analysis = {problem.empty() ? SoundAnalysis::State::done : SoundAnalysis::State::failed, problem, peak};
        }
        if (const auto known = corrections_.find(digest); known != corrections_.end())
            for (const auto& [field, value] : known->second) library::correct(sound.tags, field, value);
        library::agree(sound.tags, sound.facts);
        const auto match = library::match(sound, search);
        if (match == library::Match::yes) result.push_back(std::move(sound));
        else if (match == library::Match::unknown) {
            if (unknown) ++*unknown;
            if (search.unsure) unsure.push_back(std::move(sound));
        }
    }
    const auto by_name = [](const LibrarySound& sound) { return std::tuple(lower(sound.name), sound.id); };
    std::ranges::sort(result, {}, by_name);
    std::ranges::sort(unsure, {}, by_name);
    std::ranges::move(unsure, std::back_inserter(result));
    return result;
}

LibrarySound SampleLibrary::find(std::string_view id) const {
    if (!valid_content_digest(id)) throw Error(ErrorCode::invalid, "Invalid sound ID");
    std::call_once(index_read_, [this] { read_index(); }); // A command line client that did not scan knows the last one.
    const std::scoped_lock guard(lock_);
    auto found = list_locked({}, id);
    if (found.empty()) throw Error(ErrorCode::missing, "The library has no such sound");
    return std::move(found.front());
}

fs::path SampleLibrary::file(std::string_view id) const {
    std::vector<fs::path> copies;
    {
        const std::scoped_lock guard(lock_);
        for (const auto& [path, file] : files_) if (file.id == id) copies.push_back(path_of(path));
    }
    std::error_code ignored;
    const auto found = std::ranges::find_if(copies, [&](const auto& path) { return fs::is_regular_file(path, ignored); });
    return found == copies.end() ? fs::path{} : *found;
}

SampleLibrary::Loaded SampleLibrary::load(std::string_view id) const {
    auto name = find(id).name;
    std::vector<fs::path> copies;
    AssetMedia::Converter convert{};
    {
        const std::scoped_lock guard(lock_);
        if (const auto known = loaded_.find(id); known != loaded_.end())
            if (auto content = known->second.lock()) return {std::move(name), std::move(content)};
        for (const auto& [path, file] : files_) if (file.id == id) copies.push_back(path_of(path));
        convert = formats_.convert;
    }
    std::optional<Error> refused;
    for (const auto& path : copies) {
        try {
            auto staged = StagedAudioImport::inspect(path, true, true);
            if (staged.info().format != "WAV" && !convert) throw Error(ErrorCode::format, "Only the desktop can read " + staged.info().format + " files");
            auto content = staged.admit(convert, id).content;
            const std::scoped_lock guard(lock_);
            std::erase_if(loaded_, [](const auto& item) { return item.second.expired(); });
            loaded_.insert_or_assign(std::string(id), content);
            return {std::move(name), std::move(content)};
        } catch (const Error& error) {
            if (!refused || refused->code == ErrorCode::missing) refused.emplace(error);
        }
    }
    if (!refused || refused->code == ErrorCode::missing)
        throw Error(ErrorCode::missing, "The file of \"" + name + "\" is not there now. Its folder may be on a disconnected drive");
    throw Error(refused->code, "Cannot use \"" + name + "\": " + refused->what());
}

SampleLibrary::Added SampleLibrary::add(const AudioAssetContent& content, std::string_view name) {
    const std::scoped_lock editing(edit_lock_);
    if (own_.empty()) throw Error(ErrorCode::io, "The folder of the user's application data is unknown");
    std::call_once(index_read_, [this] { read_index(); });
    const auto& metadata = content.metadata();
    const auto root = text_of(own_);
    const auto kept = [&] {
        const std::scoped_lock guard(lock_);
        std::error_code ignored;
        return std::ranges::any_of(files_, [&](const auto& item) {
            return item.second.id == metadata.digest && item.second.root == root && fs::exists(path_of(item.first), ignored);
        });
    }();
    if (kept) return {find(metadata.digest), false};
    if (metadata.bytes > max_library_file_bytes) throw Error(ErrorCode::limit, "A sound of the library holds at most 512 MB");
    std::error_code error;
    fs::create_directories(own_, error);
    if (error) throw Error(ErrorCode::io, "Cannot create the folder of the sample library: " + error.message());
    auto plain_name = file_name_part(name, max_output_name_bytes);
    if (plain_name.empty()) plain_name = "Sound";
    const auto target = available_output(own_, output_file_name(plain_name, ".wav"));
    const auto bytes = content.encoded();
    AtomicFile file(OutputDestination(target), false, bytes.size());
    file.stream().write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.seal();
    file.publish();
    {
        const std::scoped_lock guard(lock_);
        files_.insert_or_assign(text_of(target), File{root, text_of(target.filename()), bytes.size(),
            static_cast<std::int64_t>(fs::last_write_time(target, error).time_since_epoch().count()), metadata.digest, "WAV",
            SoundFacts{metadata.rate, metadata.channels, metadata.frames}, scan_number_});
        ++changes_;
    }
    write_index();
    return {find(metadata.digest), true};
}

LibrarySound SampleLibrary::remove(std::string_view id) {
    const std::scoped_lock editing(edit_lock_);
    auto sound = find(id);
    if (!sound.own) throw Error(ErrorCode::invalid, "This sound lies in a folder that you added. KJ never changes the files there");
    std::vector<std::string> copies;
    {
        const std::scoped_lock guard(lock_);
        const auto root = text_of(own_);
        for (const auto& [path, file] : files_) if (file.id == id && file.root == root) copies.push_back(path);
    }
    const auto removed = own_ / "Removed";
    std::error_code error;
    fs::create_directories(removed, error);
    for (const auto& path : copies) {
        const auto file = path_of(path);
        if (!error) fs::rename(file, available_output(removed, text_of(file.filename())), error);
        if (error) throw Error(ErrorCode::io, "Cannot remove the sound: " + error.message());
        const std::scoped_lock guard(lock_);
        files_.erase(path);
        ++changes_;
    }
    write_index();
    return sound;
}

void write_library_sound(std::ostream& out, const LibrarySound& sound) {
    out << "{\"id\":\"" << sound.id << "\",\"name\":" << json_quote(sound.name) << ",\"source\":" << json_quote(sound.source)
        << ",\"folder\":" << json_quote(sound.folder) << ",\"format\":" << json_quote(sound.format) << ",\"bytes\":" << sound.bytes;
    if (const auto& facts = sound.facts)
        out << ",\"milliseconds\":" << facts->frames * 1000 / facts->rate << ",\"frames\":" << facts->frames << ",\"sampleRateHz\":" << facts->rate
            << ",\"channels\":" << facts->channels;
    else out << ",\"milliseconds\":null,\"frames\":null,\"sampleRateHz\":null,\"channels\":null";
    constexpr std::array states{"waiting", "done", "failed"};
    const auto& analysis = sound.analysis;
    out << ",\"peakDbfs\":";
    if (analysis.peak_dbfs) out << std::round(*analysis.peak_dbfs * 100) / 100;
    else out << "null";
    out << ",\"tags\":";
    library::write_tags(out, sound.tags);
    out << ",\"analysis\":{\"state\":\"" << states[static_cast<std::size_t>(analysis.state)] << "\",\"version\":" << sound_tags_version
        << ",\"problem\":" << (analysis.problem.empty() ? "null" : json_quote(analysis.problem)) << '}';
    if (sound.transpose) out << ",\"transpose\":" << *sound.transpose;
    out << ",\"copies\":" << sound.copies << ",\"available\":" << (sound.available ? "true" : "false")
        << ",\"inOwnFolder\":" << (sound.own ? "true" : "false") << '}';
}

void write_library_folders(std::ostream& out, const SampleLibrary& library, bool paths) {
    constexpr std::array states{"waiting", "found", "missing", "incomplete"};
    out << '[';
    bool first = true;
    for (const auto& folder : library.folders()) {
        if (!std::exchange(first, false)) out << ',';
        out << "{\"name\":" << json_quote(folder.name);
        if (paths) out << ",\"path\":" << json_quote(text_of(folder.path));
        out << ",\"own\":" << (folder.own ? "true" : "false") << ",\"state\":\"" << states[static_cast<std::size_t>(folder.state)]
            << "\",\"problem\":" << (folder.problem.empty() ? "null" : json_quote(folder.problem)) << ",\"files\":" << folder.sounds << ",\"unreadable\":[";
        for (std::size_t i = 0; i < folder.unreadable.size(); ++i) out << (i ? "," : "") << json_quote(folder.unreadable[i]);
        out << "]}";
    }
    out << ']';
}

void write_library_page(std::ostream& out, const SampleLibrary& library, const LibraryFilter& filter, std::uint64_t offset, std::size_t limit) {
    std::size_t unknown{};
    const auto sounds = library.list(filter, &unknown);
    const auto first = static_cast<std::size_t>(std::min<std::uint64_t>(offset, sounds.size()));
    const auto last = first + std::min(limit, sounds.size() - first);
    out << "{\"items\":[";
    for (auto i = first; i < last; ++i) {
        if (i != first) out << ',';
        write_library_sound(out, sounds[i]);
    }
    const auto progress = library.progress();
    out << "],\"total\":" << sounds.size() << ",\"offset\":" << offset << ",\"nextOffset\":" << (last < sounds.size() ? std::to_string(last) : "null") << ",\"unknown\":" << unknown << ",\"folders\":";
    write_library_folders(out, library, false);
    out << ",\"scan\":{\"running\":" << (progress.running ? "true" : "false") << ",\"filesRead\":" << progress.read << "},\"analysis\":{\"running\":" << (progress.analyzing ? "true" : "false")
        << ",\"remaining\":" << progress.waiting << "}}";
}

fs::path default_sample_folder() { return user_folder("KJ_SAMPLES", "Samples", false); }
fs::path default_library_data_folder() { return user_folder("KJ_LIBRARY", "Library", false); }

} // namespace kj
