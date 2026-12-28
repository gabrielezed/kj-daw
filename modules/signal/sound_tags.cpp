#include <kj/sound_tags.hpp>

#include "sound_class.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

// The limits and the confidences below come from generated sounds with known answers. docs/verification/sound-tags.md
// names the sounds and gives the results on others that played no part in the choice.
namespace kj {
namespace {

constexpr unsigned from_name = 95;
constexpr double strong_attack = 30, longest_one_shot = 6; // Percent and seconds

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& ch : result) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
    return result;
}

std::optional<SampleScale> scale_word(std::string_view word) {
    const auto text = lower(word);
    if (word == "m" || text == "min" || text == "minor") return SampleScale::minor;
    if (text == "maj" || text == "major") return SampleScale::major;
    return std::nullopt;
}

// Reads the tonic and leaves the rest of the word.
std::optional<int> take_tonic(std::string_view& word) {
    constexpr std::array notes{9, 11, 0, 2, 4, 5, 7}; // From A
    if (word.empty() || word[0] < 'A' || word[0] > 'G') return std::nullopt;
    auto tonic = notes[static_cast<std::size_t>(word[0] - 'A')];
    word.remove_prefix(1);
    if (!word.empty() && (word[0] == '#' || word[0] == 'b')) {
        tonic += word[0] == '#' ? 1 : 11;
        word.remove_prefix(1);
    }
    return tonic % 12;
}

std::vector<std::string_view> words_of(std::string_view name) {
    const auto part = [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '#'; };
    std::vector<std::string_view> words;
    for (std::size_t i = 0; i < name.size();) {
        const auto first = i;
        while (i < name.size() && part(name[i])) ++i;
        if (i > first) words.push_back(name.substr(first, i - first));
        else ++i;
    }
    return words;
}

struct ClassWords {
    SoundClass source;
    std::string_view words; // Between spaces
};
constexpr std::array class_words{
    ClassWords{SoundClass::kick, " kick bd bassdrum "}, ClassWords{SoundClass::snare, " snare snr rimshot "}, ClassWords{SoundClass::clap, " clap handclap "},
    ClassWords{SoundClass::hat, " hat hihat hh chh ohh openhat closedhat "}, ClassWords{SoundClass::cymbal, " cymbal crash ride splash china "}, ClassWords{SoundClass::tom, " tom "},
    ClassWords{SoundClass::percussion, " perc percussion shaker conga bongo cowbell clave tambourine woodblock triangle maraca djembe rim snap "},
    ClassWords{SoundClass::drums, " drumloop breakbeat break "}, ClassWords{SoundClass::bass, " bass "}, ClassWords{SoundClass::voice, " voice vocal vox acapella "},
    ClassWords{SoundClass::instrument, " instrument synth piano pad lead organ guitar pluck chord flute sax trumpet brass violin cello string "},
    ClassWords{SoundClass::effect, " effect fx sfx riser impact sweep uplifter downlifter atmosphere ambience "}};

// `SnareRim_02` holds the words snare, rim and 02.
std::optional<SoundClass> class_from(std::string_view name) {
    std::vector<std::string> words;
    char before = 0;
    for (const auto ch : name) {
        const bool upper = ch >= 'A' && ch <= 'Z', letter = upper || (ch >= 'a' && ch <= 'z');
        const bool follows = (before >= 'a' && before <= 'z') || (before >= 'A' && before <= 'Z' && upper);
        const bool capital = words.size() && words.back().size() == 1 && before >= 'A' && before <= 'Z';
        if (letter && (follows ? !(upper && before >= 'a') : capital)) words.back() += ch;
        else if (letter) words.emplace_back(1, ch);
        before = ch;
    }
    std::optional<SoundClass> result;
    for (std::size_t i = 0; i < words.size(); ++i) {
        auto word = lower(words[i]);
        if (word.size() > 3 && word.back() == 's' && word != "brass" && word != "bass") word.pop_back();
        const auto next = i + 1 < words.size() ? lower(words[i + 1]) : std::string{};
        if (word == "drum") {
            if (i && lower(words[i - 1]) == "bass") result = SoundClass::kick;
            else if (next == "loop" || next == "loops") result = SoundClass::drums;
            continue;
        }
        for (const auto& entry : class_words) if (entry.words.find(' ' + word + ' ') != std::string_view::npos) result = entry.source;
    }
    return result;
}

// The last ones count, because a file says more than its folder.
struct Named {
    std::optional<SoundKind> kind{};
    std::optional<MusicalKey> key{};
};
Named read_name(std::string_view name) {
    Named result;
    const auto words = words_of(name);
    for (std::size_t i = 0; i < words.size(); ++i) {
        const auto word = lower(words[i]);
        const auto next = i + 1 < words.size() ? words[i + 1] : std::string_view{};
        if (word == "loop" || word == "loops") result.kind = SoundKind::loop;
        else if (word == "oneshot" || word == "oneshots" || (word == "one" && (lower(next) == "shot" || lower(next) == "shots"))) result.kind = SoundKind::one_shot;
        auto rest = words[i];
        const auto tonic = take_tonic(rest);
        if (!tonic) continue;
        // A letter alone means nothing in a name, so the scale must be written.
        if (const auto scale = scale_word(rest.empty() ? next : rest); scale && !(rest.empty() && next == "m")) result.key = MusicalKey{*tonic, *scale};
    }
    return result;
}

std::optional<Tag<SoundKind>> kind_of(const SampleAnalysis& analysis, std::size_t strong, double seconds, double longest_note) {
    if (!analysis.tempos.empty()) {
        const auto& best = analysis.tempos.front();
        if (best.beats) return Tag{SoundKind::loop, 92u, TagOrigin::detected};
        if (best.origin == SampleTempoOrigin::voice || strong < 4) return std::nullopt;
        return Tag{SoundKind::phrase, best.confidence >= 60 ? 85u : 65u, TagOrigin::detected};
    }
    if (longest_note >= 0.75 && seconds < 2 * longest_one_shot) return Tag{SoundKind::one_shot, 95u, TagOrigin::detected};
    if (strong > 2 || seconds >= longest_one_shot) return std::nullopt;
    // Several notes without a second attack are a glide more often than a melody.
    const auto notes = std::ranges::count(analysis.notes.segments, SampleSegmentKind::note, &SampleSegment::kind);
    return Tag{SoundKind::one_shot, strong == 2 ? 90u : notes > 2 ? 80u : 95u, TagOrigin::detected};
}

// A name says more than the audio about the class, but the confidence shows when the two do not agree.
void name_class(SoundTags& tags, SoundClass named) {
    const auto family = family_of(named);
    const bool same = tags.source && tags.source->value == named;
    const bool against = !same && ((tags.source && tags.source->confidence >= 90) || (family && tags.family && tags.family->value != *family));
    tags.source = Tag{named, same ? from_name : against ? 50u : 80u, TagOrigin::name};
    if (!tags.family && family) tags.family = Tag{*family, 80u, TagOrigin::name};
}

std::optional<Tag<SoundKey>> key_of(const SampleKeys& keys) {
    if (keys.candidates.empty()) return std::nullopt;
    const auto& best = keys.candidates.front();
    const MusicalKey first{best.tonic, best.scale};
    if (!keys.ambiguous || keys.candidates.size() < 2) {
        if (best.score < 60) return std::nullopt;
        return Tag{SoundKey{first}, best.score >= 90 ? 95u : 70u, TagOrigin::detected};
    }
    if (best.score < 70) return std::nullopt;
    const auto& other = keys.candidates[1];
    return Tag{SoundKey{first, MusicalKey{other.tonic, other.scale}}, 70u, TagOrigin::detected};
}

std::optional<Tag<SoundTempo>> tempo_of(const SampleAnalysis& analysis) {
    if (analysis.tempos.empty() || analysis.pulse) return std::nullopt;
    const auto& best = analysis.tempos.front();
    const SoundTempo tempo{std::llround(best.bpm * 1000), best.beats};
    if (best.origin == SampleTempoOrigin::file) return Tag{tempo, from_name, TagOrigin::name};
    // Outside the usual range, half or double the tempo fits a loop about as well.
    if (best.beats) return Tag{tempo, best.bpm >= 90 && best.bpm < 145 ? 95u : 50u, TagOrigin::detected};
    if (best.origin == SampleTempoOrigin::rhythm && best.confidence >= 60 && best.bpm >= 100 && best.bpm < 145) return Tag{tempo, 90u, TagOrigin::detected};
    return std::nullopt;
}

} // namespace

std::optional<SoundFamily> family_of(SoundClass source) noexcept {
    if (source == SoundClass::effect) return std::nullopt;
    return source <= SoundClass::drums ? SoundFamily::percussive : SoundFamily::tonal;
}

std::optional<MusicalKey> parse_musical_key(std::string_view text) {
    const auto tonic = take_tonic(text);
    if (!tonic) return std::nullopt;
    if (!text.empty() && text[0] == ' ') text.remove_prefix(1);
    const auto scale = text.empty() ? SampleScale::major : scale_word(text);
    return scale ? std::optional(MusicalKey{*tonic, *scale}) : std::nullopt;
}

SoundTags tag_sound(const SampleView& view, std::string_view name, std::span<const double> hints, std::stop_token stop) {
    const auto analysis = analyze_sample(view, SampleContext{{}, {hints.begin(), hints.end()}}, stop);
    if (analysis.notes.texture == SampleTexture::silent) return {};
    const auto attacks = detect_sample_attacks(view, stop);
    const auto strong = static_cast<std::size_t>(std::ranges::count_if(attacks, [](const SampleCut& cut) { return cut.strength >= strong_attack; }));
    const auto frames = static_cast<double>(view.range.end - view.range.start);
    const SampleSegment* longest{};
    for (const auto& segment : analysis.notes.segments)
        if (segment.kind == SampleSegmentKind::note && (!longest || segment.frames.end - segment.frames.start > longest->frames.end - longest->frames.start)) longest = &segment;
    const auto share = longest ? static_cast<double>(longest->frames.end - longest->frames.start) / frames : 0;
    const auto named = read_name(name);

    SoundTags tags;
    tags.kind = named.kind ? Tag{*named.kind, from_name, TagOrigin::name} : kind_of(analysis, strong, frames / view.rate, share);
    const bool one_shot = tags.kind && tags.kind->value == SoundKind::one_shot;
    // A glide passes many notes and stays on none.
    if (one_shot && share >= 0.25) tags.root = Tag{SoundRoot{longest->note, static_cast<int>(std::lround(longest->cents))}, 95u, TagOrigin::detected};
    if (named.key) tags.key = Tag{SoundKey{*named.key}, from_name, TagOrigin::name};
    else if (!one_shot) tags.key = key_of(analysis.keys);
    if (!one_shot) tags.tempo = tempo_of(analysis);
    const auto heard = sample::classify(view, analysis.notes, attacks, stop);
    tags.family = heard.family;
    tags.source = heard.source;
    if (const auto from = class_from(name)) name_class(tags, *from);
    return tags;
}

} // namespace kj
