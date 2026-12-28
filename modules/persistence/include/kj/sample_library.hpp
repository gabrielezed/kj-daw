#pragma once

#include <kj/asset_media.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace kj {

inline constexpr std::size_t max_library_folders = 32; // Added by the musician, beside the one of KJ.
inline constexpr std::size_t max_library_files = 100'000;
inline constexpr std::size_t max_library_file_bytes = std::size_t{512} * 1024 * 1024;
inline constexpr std::string_view own_library_folder_name = "KJ Samples";

// What a sound file states about itself.
struct SoundFacts {
    unsigned rate{}, channels{};
    std::uint64_t frames{};
    bool operator==(const SoundFacts&) const = default;
};

// ADR-115: one sound of the library. The ID is the SHA-256 of the file, so copies are one sound and a renamed file keeps it.
struct LibrarySound {
    std::string id, name;
    std::string source, folder; // The display name of an added folder, and the path inside it. Never an absolute path.
    std::string format;
    std::uint64_t bytes{};
    std::optional<SoundFacts> facts{}; // Empty for a format that this client cannot read.
    std::size_t copies{1};
    bool available{};
    bool own{}; // Some copy lies in the folder of KJ.
};

struct LibraryFolder {
    enum class State { waiting, found, missing, incomplete };
    std::filesystem::path path;
    std::string name; // Unique. The only part that agents see.
    bool own{};
    State state{};
    std::string problem{};
    std::size_t sounds{};
};

struct LibraryFilter {
    std::string text{};   // Every word must appear in the name or the folder, in any order.
    std::string source{}; // The name of one folder.
};

// ADR-115: the sounds that the musician keeps outside any project. KJ writes only in its own folder: the files of the
// added folders are read and never changed. The list of folders is a setting. The index is a cache that a scan rebuilds.
// Every call is thread-safe.
class SampleLibrary {
public:
    // Reads the facts of a file that is not WAV, and decodes one. The desktop supplies both.
    struct Formats {
        std::function<SoundFacts(std::span<const std::uint8_t>)> inspect{};
        AssetMedia::Converter convert{};
    };

    // `own` holds the sounds that KJ writes and `data` the folder list and the index. The first write creates them.
    SampleLibrary(std::filesystem::path own, std::filesystem::path data);
    ~SampleLibrary();
    SampleLibrary(const SampleLibrary&) = delete;
    SampleLibrary& operator=(const SampleLibrary&) = delete;

    void use_formats(Formats);

    std::vector<LibraryFolder> folders() const; // The one of KJ first.
    void add_folder(const std::filesystem::path&);
    void change_folder(const std::filesystem::path& from, const std::filesystem::path& to);
    void remove_folder(const std::filesystem::path&);

    // Reads what changed in the folders. Files that kept their size and date are not read again.
    void scan(std::stop_token = {});
    // The same on a thread of the library. A scan that runs already starts again afterwards.
    void start_scan();
    void stop();
    struct Progress { bool running{}; std::size_t read{}; };
    Progress progress() const;

    std::vector<LibrarySound> list(const LibraryFilter& = {}) const; // By name.
    LibrarySound find(std::string_view id) const;
    struct Loaded { std::string name; std::shared_ptr<const AudioAssetContent> content; };
    // Decodes a sound for a project. Refuses a file that changed since it was indexed.
    Loaded load(std::string_view id) const;
    // Keeps a recording in the folder of KJ. `added` is false when the folder has it already.
    struct Added { LibrarySound sound; bool added{}; };
    Added add(const AudioAssetContent&, std::string_view name);
    // Moves the copies in the folder of KJ to its folder `Removed`. Refuses a sound that lies only in an added folder.
    LibrarySound remove(std::string_view id);

    const std::filesystem::path& own_folder() const noexcept { return own_; }

private:
    struct File {
        std::string root;     // The path of the library folder that holds it.
        std::string relative; // With forward slashes.
        std::uint64_t bytes{};
        std::int64_t changed{};
        std::string id, format; // Empty for a file that holds no usable audio.
        std::optional<SoundFacts> facts{};
        std::uint64_t seen{}; // The last scan that found it.
    };
    struct Root {
        std::filesystem::path path;
        LibraryFolder::State state{};
        std::string problem{};
    };
    using Files = std::map<std::string, File>; // By full path.

    std::vector<LibraryFolder> folders_locked() const;
    std::vector<LibrarySound> list_locked(const LibraryFilter&, std::string_view id) const;
    std::vector<std::filesystem::path> read_folder_list() const;
    void use_folders(const std::vector<std::filesystem::path>& added);
    void edit_folders(const std::function<void(std::vector<std::filesystem::path>&)>&);
    void read_index() const;
    void write_index() const;
    void run_scan(std::stop_token);
    void scan_root(const std::filesystem::path&, std::uint64_t number, const std::vector<std::filesystem::path>& others, const std::stop_token&);
    void settle(const std::string& root, LibraryFolder::State, std::string problem, std::uint64_t number, bool complete);

    const std::filesystem::path own_, data_;
    mutable std::mutex lock_;       // Guards everything below. Never held while a sound file is read.
    std::mutex edit_lock_;          // One change of the folders or of the own files at a time.
    mutable std::mutex index_lock_; // One writer in the data folder.
    mutable std::once_flag index_read_;
    std::mutex scan_lock_;          // One scan at a time.
    std::vector<Root> roots_;       // The one of KJ first.
    mutable Files files_; // Reading the index fills it.
    Formats formats_;
    std::uint64_t scan_number_{};
    Progress progress_;
    bool again_{};
    mutable std::map<std::string, std::weak_ptr<const AudioAssetContent>, std::less<>> loaded_;
    std::jthread worker_;
};

// JSON without absolute paths, for agents and the CLI. A page holds the sounds, the folders and the state of the scan.
void write_library_sound(std::ostream&, const LibrarySound&);
void write_library_page(std::ostream&, const SampleLibrary&, const LibraryFilter&, std::uint64_t offset, std::size_t limit);
void write_library_folders(std::ostream&, const SampleLibrary&, bool paths);

std::filesystem::path default_sample_folder();       // `KJ_SAMPLES`, or KJ/Samples in the user's application data.
std::filesystem::path default_library_data_folder(); // `KJ_LIBRARY`, or KJ/Library beside it.

} // namespace kj
