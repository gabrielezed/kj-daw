#include "library_tags.hpp"

#include <kj/foundation.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <istream>
#include <limits>
#include <ostream>
#include <sstream>

namespace kj::library {
namespace {

constexpr std::array<std::string_view, 3> kinds{"one-shot", "loop", "phrase"}, origins{"detected", "name", "musician"};
constexpr double slowest = 20, fastest = 400; // BPM

[[noreturn]] void refuse(const std::string& message) { throw Error(ErrorCode::invalid, message); }

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& ch : result) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
    return result;
}

std::optional<double> number(std::string_view text) {
    double value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, std::chars_format::fixed);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}

std::optional<int> whole(std::string_view text, int low, int high) {
    const auto value = number(text);
    if (!value || *value < low || *value > high || *value != std::floor(*value)) return std::nullopt;
    return static_cast<int>(*value);
}

SoundKind kind_of(std::string_view text) {
    const auto found = std::ranges::find(kinds, text);
    if (found == kinds.end()) refuse("The kind of a sound is one-shot, loop or phrase");
    return static_cast<SoundKind>(found - kinds.begin());
}

MusicalKey key_of(std::string_view text) {
    std::string name(text);
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'g') name[0] = static_cast<char>(name[0] - 32);
    const auto key = parse_musical_key(name);
    if (!key) refuse("Write a key as Am, F#m, Bb or C");
    return *key;
}

int note_of(std::string_view text) {
    const auto note = whole(text, 0, 127);
    if (!note) refuse("The root of a sound is a MIDI note from 0 to 127");
    return *note;
}

Search::Range range_of(std::string_view text, const char* expected) {
    const auto dash = text.find('-');
    if (dash == std::string_view::npos || text.size() == 1) refuse(expected);
    const auto low = dash == 0 ? 0 : number(text.substr(0, dash));
    const auto high = dash + 1 == text.size() ? std::numeric_limits<double>::infinity() : number(text.substr(dash + 1));
    if (!low || !high || *low > *high) refuse(expected);
    return {*low, *high};
}

// Relative keys hold the same notes, so both count as their major one.
int notes_of(const MusicalKey& key) { return (key.tonic + (key.scale == SampleScale::minor ? 3 : 0)) % 12; }

// The smallest shift within the limit that brings one key to the notes of the other.
std::optional<int> shift_between(const MusicalKey& from, const MusicalKey& to, int limit) {
    auto shift = (notes_of(to) - notes_of(from) + 12) % 12;
    if (shift > 6) shift -= 12;
    return std::abs(shift) <= limit ? std::optional(shift) : std::nullopt;
}

} // namespace

Search read_search(std::string_view text) {
    Search search;
    std::istringstream stream{std::string(text)};
    for (std::string word; stream >> word;) {
        const auto colon = word.find(':');
        if (colon == std::string::npos) {
            search.words.push_back(lower(word));
            continue;
        }
        const auto field = lower(std::string_view(word).substr(0, colon));
        const auto value = std::string_view(word).substr(colon + 1);
        if (field == "kind") search.kind = kind_of(lower(value));
        else if (field == "root") search.root = note_of(value);
        else if (field == "key") search.key = key_of(value);
        else if (field == "transpose") {
            const auto limit = whole(value, 0, 6);
            if (!limit) refuse("transpose holds the most semitones to move a sound, from 0 to 6");
            search.transpose = *limit;
        } else if (field == "tempo") {
            const auto exact = number(value);
            search.tempo = exact ? Search::Range{*exact - 1, *exact + 1} : range_of(value, "Write a tempo as 92 or 85-95");
        } else if (field == "length") search.length = range_of(value, "Write a length in seconds as 0.5-2, -1 or 4-");
        else if (field == "confidence") {
            const auto least = whole(value, 0, 100);
            if (!least) refuse("confidence is a percentage from 0 to 100");
            search.confidence = static_cast<unsigned>(*least);
        } else refuse("Unknown filter \"" + field + "\". The filters are kind, root, key, transpose, tempo, length and confidence");
    }
    return search;
}

Match match(LibrarySound& sound, const Search& search) {
    bool unknown = false;
    const auto check = [&](const auto& wanted, const auto& tag, const auto& accepts) {
        if (!wanted) return true;
        if (tag && (tag->origin == TagOrigin::musician || tag->confidence >= search.confidence)) return accepts(tag->value);
        unknown = true;
        return true;
    };
    const auto& tags = sound.tags;
    if (search.length) {
        if (!sound.facts) unknown = true;
        else {
            const auto seconds = static_cast<double>(sound.facts->frames) / sound.facts->rate;
            if (seconds < search.length->low || seconds > search.length->high) return Match::no;
        }
    }
    if (!check(search.kind, tags.kind, [&](SoundKind kind) { return kind == *search.kind; })) return Match::no;
    if (!check(search.root, tags.root, [&](const SoundRoot& root) { return root.note == *search.root; })) return Match::no;
    if (!check(search.tempo, tags.tempo, [&](const SoundTempo& tempo) {
            const auto bpm = static_cast<double>(tempo.milli_bpm) / 1000;
            return std::ranges::any_of(std::array{bpm, 2 * bpm, bpm / 2}, [&](double value) { return value >= search.tempo->low && value <= search.tempo->high; });
        })) return Match::no;
    if (!check(search.key, tags.key, [&](const SoundKey& key) {
            sound.transpose = shift_between(key.key, *search.key, search.transpose);
            if (key.second)
                if (const auto other = shift_between(*key.second, *search.key, search.transpose); other && (!sound.transpose || std::abs(*other) < std::abs(*sound.transpose)))
                    sound.transpose = other;
            return sound.transpose.has_value();
        })) return Match::no;
    return unknown ? Match::unknown : Match::yes;
}

void correct(SoundTags& tags, std::string_view field, std::string_view value) {
    const bool none = value == "none"; // The sound has no such thing, whatever the analysis says.
    if (field == "kind") tags.kind = none ? std::nullopt : std::optional(Tag{kind_of(value)});
    else if (field == "root") tags.root = none ? std::nullopt : std::optional(Tag{SoundRoot{note_of(value)}});
    else if (field == "key") tags.key = none ? std::nullopt : std::optional(Tag{SoundKey{key_of(value)}});
    else if (field == "tempo") {
        const auto bpm = none ? std::nullopt : number(value);
        if (!none && (!bpm || *bpm < slowest || *bpm > fastest)) refuse("A tempo is between 20 and 400 BPM");
        tags.tempo = none ? std::nullopt : std::optional(Tag{SoundTempo{std::llround(*bpm * 1000)}});
    } else refuse("The tags of a sound are kind, root, key and tempo");
}

void agree(SoundTags& tags, const std::optional<SoundFacts>& facts) {
    const auto unset = [](auto& tag) { if (tag && tag->origin == TagOrigin::detected) tag.reset(); };
    if (tags.kind && tags.kind->value == SoundKind::one_shot) unset(tags.tempo);
    else unset(tags.root);
    if (!tags.tempo || tags.tempo->origin != TagOrigin::musician || !facts || !tags.kind || tags.kind->value != SoundKind::loop) return;
    const auto beats = static_cast<double>(facts->frames) / facts->rate * static_cast<double>(tags.tempo->value.milli_bpm) / 60'000;
    if (std::abs(beats - std::round(beats)) < 0.1) tags.tempo->value.beats = static_cast<unsigned>(std::lround(beats));
}

// Each field is one letter, its numbers, its confidence and its origin.
std::string encode(const SoundTags& tags) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    const auto end = [&](const auto& tag) { out << ' ' << tag.confidence << ' ' << static_cast<int>(tag.origin); };
    if (const auto& tag = tags.kind) out << " k " << static_cast<int>(tag->value), end(*tag);
    if (const auto& tag = tags.root) out << " r " << tag->value.note << ' ' << tag->value.cents, end(*tag);
    if (const auto& tag = tags.key) {
        const auto write = [&](const MusicalKey& key) { out << ' ' << key.tonic + (key.scale == SampleScale::minor ? 12 : 0); };
        out << " y";
        write(tag->value.key);
        write(tag->value.second.value_or(tag->value.key));
        end(*tag);
    }
    if (const auto& tag = tags.tempo) out << " t " << tag->value.milli_bpm << ' ' << tag->value.beats, end(*tag);
    return std::move(out).str();
}

SoundTags decode(std::istream& in) {
    SoundTags tags;
    const auto read = [&](auto low, auto high) {
        auto value = low;
        if (!(in >> value) || value < low || value > high) throw Error(ErrorCode::format, "Damaged tags");
        return value;
    };
    const auto tag = [&]<typename Value>(Value value) {
        const auto confidence = static_cast<unsigned>(read(0, 100));
        return Tag<Value>{value, confidence, static_cast<TagOrigin>(read(0, 2))};
    };
    for (char field{}; in >> field;) {
        if (field == 'k') tags.kind = tag(static_cast<SoundKind>(read(0, 2)));
        else if (field == 'r') {
            const auto note = read(0, 127);
            tags.root = tag(SoundRoot{note, read(-100, 100)});
        } else if (field == 'y') {
            const auto first = read(0, 23), second = read(0, 23);
            const auto key = [](int index) { return MusicalKey{index % 12, index < 12 ? SampleScale::major : SampleScale::minor}; };
            tags.key = tag(SoundKey{key(first), first == second ? std::nullopt : std::optional(key(second))});
        } else if (field == 't') {
            const auto bpm = read(std::int64_t{1}, std::int64_t{1'000'000});
            tags.tempo = tag(SoundTempo{bpm, static_cast<unsigned>(read(0, 100'000))});
        } else throw Error(ErrorCode::format, "Damaged tags");
    }
    return tags;
}

void write_tags(std::ostream& out, const SoundTags& tags) {
    const auto end = [&](const auto& tag) {
        out << ",\"confidence\":";
        if (tag.origin == TagOrigin::musician) out << "null";
        else out << tag.confidence;
        out << ",\"origin\":\"" << origins[static_cast<std::size_t>(tag.origin)] << "\"}";
    };
    const auto name = [](const MusicalKey& key) { return json_quote(sample_key_name(key.tonic, key.scale)); };
    out << "{\"kind\":";
    if (const auto& tag = tags.kind) out << "{\"value\":\"" << kinds[static_cast<std::size_t>(tag->value)] << '"', end(*tag);
    else out << "null";
    out << ",\"root\":";
    if (const auto& tag = tags.root) out << "{\"note\":" << tag->value.note << ",\"cents\":" << tag->value.cents, end(*tag);
    else out << "null";
    out << ",\"key\":";
    if (const auto& tag = tags.key) out << "{\"value\":" << name(tag->value.key) << ",\"second\":" << (tag->value.second ? name(*tag->value.second) : "null"), end(*tag);
    else out << "null";
    out << ",\"tempo\":";
    if (const auto& tag = tags.tempo) {
        out << "{\"milliBpm\":" << tag->value.milli_bpm << ",\"beats\":";
        if (tag->value.beats) out << tag->value.beats;
        else out << "null";
        end(*tag);
    } else out << "null";
    out << '}';
}

} // namespace kj::library
