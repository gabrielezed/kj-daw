#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>
#include <span>
#include <unordered_map>
#include <vector>

namespace kj {

// The compact history of ADR-119: one append-only file of documents and small records, each found by the SHA-256 of its
// content. A document is stored as its difference from the one before it. The owner holds the writer lock of the project.
class HistoryPack {
public:
    enum class Kind : std::uint8_t { document = 1, checkpoint = 2 };
    struct Entry {
        std::string id;
        Kind kind{};
        std::string base; // Empty for a complete copy.
        std::uint64_t size{}, stored{};
        unsigned depth{}; // Differences to apply after the complete copy.
    };

    // Reads the index and changes nothing. A missing file is an empty pack.
    explicit HistoryPack(std::filesystem::path file);

    bool contains(std::string_view id) const { return index_.contains(std::string(id)); }
    // The exact content, always verified. Throws `missing` for an unknown ID and `format` for one that is damaged.
    std::string read(std::string_view id) const;
    // Prepares the content for the next commit and returns its ID. `bases` name similar documents, usually the states
    // before. The one that gives the smallest difference is used.
    std::string add(Kind kind, std::string_view content, std::span<const std::string> bases = {});
    // Writes and flushes what was added. After a failure the additions stay prepared and the next commit writes them again.
    void commit();

    const std::vector<Entry>& entries() const noexcept { return entries_; }
    // Ranges that hold no readable frame. What was stored there cannot be opened, and neither can what is based on it.
    std::size_t damaged() const noexcept { return damaged_; }
    std::uint64_t bytes() const noexcept { return end_ + pending_.size(); }
    std::size_t prepared() const noexcept { return pending_.size(); }

private:
    std::filesystem::path file_;
    std::vector<Entry> entries_;
    std::vector<std::uint64_t> offsets_;                 // Of the stored bytes, beside entries_.
    std::unordered_map<std::string, std::size_t> index_; // The last frame of each ID counts.
    std::string pending_;
    std::uint64_t end_{};   // Where the next commit writes. A torn frame behind it is given up.
    std::uint64_t known_{}; // The size of the file as this object left it.
    bool uncertain_{};      // A commit failed, so the file may hold a part of it.
    std::size_t damaged_{};

    // The content used last. A series of documents is then read, or extended, without starting from its complete copy.
    mutable std::size_t recent_{SIZE_MAX};
    mutable std::string recent_content_;

    void index(Entry entry, std::uint64_t offset);
    std::string stored(std::size_t entry, std::ifstream& input) const;
    const std::string& content(std::size_t entry) const;
};

} // namespace kj
