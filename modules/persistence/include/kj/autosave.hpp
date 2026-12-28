#pragma once

#include <kj/project.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace kj {

// PERSIST-002, ADR-081: recovery copies of unsaved work. They live in one folder of the user, never beside or over a
// project file. Each open document has its own subfolder, held by a native lock while its KJ is running, so a folder
// that nobody holds belongs to a KJ that ended without saving.

inline constexpr std::size_t kept_autosave_copies = 3;     // Per document.
inline constexpr std::size_t kept_autosaved_documents = 10; // Of processes that ended.
inline constexpr std::uint64_t kept_autosave_bytes = 4ull * 1024 * 1024 * 1024;

// The document that a copy belongs to.
struct AutosaveSource {
    std::string name;              // What the musician sees as the project name.
    std::filesystem::path project; // Empty when it was never saved.
    bool writable{true};           // False when the file was open read-only, so recovered work must not return to it.
    bool operator==(const AutosaveSource&) const = default;
};

struct AutosaveInfo {
    std::string id;
    AutosaveSource source;
    std::int64_t created{};  // Milliseconds since the Unix epoch, UTC.
    bool project_changed{};  // The project file is missing or is not the one these changes were made to.
};

class AutosaveSession {
public:
    static AutosaveSession create(const std::filesystem::path& root);
    // Takes over the copies of a process that ended. Throws conflict while another KJ holds them.
    static AutosaveSession open(const std::filesystem::path& root, const std::string& id);
    AutosaveSession(AutosaveSession&&) noexcept;
    AutosaveSession& operator=(AutosaveSession&&) noexcept;
    ~AutosaveSession(); // Releases the folder and keeps the copies.

    const std::string& id() const;
    // Adds a copy and then removes the ones beyond the limit. A failure leaves the earlier copies usable. Audio that is
    // stored beside the project file or in this folder is not written again. A stop request abandons the copy.
    void write(const Project&, const AutosaveSource&, std::stop_token = {});

    struct Recovered { Project project; AutosaveInfo info; };
    // The newest copy that is intact.
    Recovered load() const;
    // Removes every copy and the folder. The session must not be used afterwards.
    void discard();

private:
    struct Impl;
    explicit AutosaveSession(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

// Work that can be recovered, newest first. Documents held by a running KJ and damaged copies are left out.
std::vector<AutosaveInfo> list_autosaves(const std::filesystem::path& root);
// Applies the limits to documents of processes that ended. The newest one always stays.
void prune_autosaves(const std::filesystem::path& root);
// Saves recovered work as a new project file. The copies stay.
void copy_autosave(const std::filesystem::path& root, const std::string& id, const std::filesystem::path& destination);

std::filesystem::path default_autosave_folder(); // Empty when the environment names no user folder.
std::filesystem::path default_recordings_folder(); // Takes that no saved project holds yet (AUDIO-005). The same.

} // namespace kj
