#pragma once

#include <kj/sample_library.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

// ADR-116: how the sample library searches, corrects and stores tags.
namespace kj::library {

// The words of a search. `kind:loop key:Am transpose:2 tempo:85-95` ask for tags, and the others for text.
struct Search {
    std::vector<std::string> words{}; // In lower case.
    std::optional<SoundKind> kind{};
    std::optional<SoundFamily> family{};
    std::optional<SoundClass> source{};
    std::optional<int> root{};
    std::optional<MusicalKey> key{};
    int transpose{};
    struct Range { double low, high; };
    std::optional<Range> tempo{}, length{}; // BPM and seconds
    unsigned confidence{};
    bool unsure{}; // Lists the sounds that match as `unknown` too.
};
Search read_search(std::string_view text);

// `unknown` when nothing speaks against a sound but a tag that the search needs is missing or too uncertain.
enum class Match { yes, no, unknown };
// Sets `transpose` on a sound that reaches the wanted key.
Match match(LibrarySound&, const Search&);

// What the musician says. Throws `invalid` for a value that the field cannot hold.
void correct(SoundTags&, std::string_view field, std::string_view value);
// Leaves out detected values that make no sense beside the others, and counts the beats of a loop whose tempo was corrected.
void agree(SoundTags&, const std::optional<SoundFacts>&);

// One line of the cache.
std::string encode(const SoundTags&);
SoundTags decode(std::istream&);

void write_tags(std::ostream&, const SoundTags&);

} // namespace kj::library
