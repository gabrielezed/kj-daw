#pragma once

#include <kj/sample_analysis.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

// ADR-116: what a sound is, in the few words that a library can search. Each value comes with the chance that it is
// right, measured in docs/verification/sound-tags.md. A value that the audio does not support well stays empty.
namespace kj {

inline constexpr unsigned sound_tags_version = 1; // Raise it when a rule changes, so that libraries analyze again.

// `one_shot`: one event. `loop`: whole bars, so it can repeat. `phrase`: several events of any other length.
enum class SoundKind { one_shot, loop, phrase };
// `detected` from the audio, `name` from the file and its name, `musician` when a person set it.
enum class TagOrigin { detected, name, musician };

template <typename Value> struct Tag {
    Value value;
    unsigned confidence{100}; // Percent. Without meaning for the musician, who knows.
    TagOrigin origin{TagOrigin::musician};
    bool operator==(const Tag&) const = default;
};

struct SoundRoot { // The one pitch of a one-shot, at A4 = 440 Hz.
    int note;
    int cents{};
    bool operator==(const SoundRoot&) const = default;
};
struct MusicalKey {
    int tonic; // 0 is C
    SampleScale scale;
    bool operator==(const MusicalKey&) const = default;
};
struct SoundKey {
    MusicalKey key;
    std::optional<MusicalKey> second{}; // About as likely. The confidence then says that one of the two is right.
    bool operator==(const SoundKey&) const = default;
};
struct SoundTempo {
    std::int64_t milli_bpm;
    unsigned beats{}; // Of a loop, otherwise 0.
    bool operator==(const SoundTempo&) const = default;
};

struct SoundTags {
    std::optional<Tag<SoundKind>> kind{};
    std::optional<Tag<SoundRoot>> root{};
    std::optional<Tag<SoundKey>> key{};
    std::optional<Tag<SoundTempo>> tempo{};
    bool operator==(const SoundTags&) const = default;
};

// `name` can hold folders. Words such as `loop`, `92bpm` and `F#min` in it count as evidence.
SoundTags tag_sound(const SampleView&, std::string_view name, std::span<const double> tempo_hints, std::stop_token = {});

// A key written as `Am`, `F#min`, `Bb major` or `C`, where a tonic alone is major. Empty for any other text.
std::optional<MusicalKey> parse_musical_key(std::string_view);

} // namespace kj
