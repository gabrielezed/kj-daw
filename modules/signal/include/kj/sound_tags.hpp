#pragma once

#include <kj/sample_analysis.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

// ADR-116: what a sound is, in the few words that a library can search. Each value comes with the chance that it is
// right, measured in docs/verification/sound-tags.md. A value that the audio does not support well stays empty.
namespace kj {

inline constexpr unsigned sound_tags_version = 2; // Raise it when a rule changes, so that libraries analyze again.

// `one_shot`: one event. `loop`: whole bars, so it can repeat. `phrase`: several events of any other length.
enum class SoundKind { one_shot, loop, phrase };
// How a sound behaves, whether or not its class is known. A tuned drum is percussive and can still have a root.
enum class SoundFamily { percussive, tonal, noise };
// `drums` is a whole beat, `percussion` any other single hit, `instrument` any pitched one but a bass, and `effect` a
// riser, an impact or an atmosphere.
enum class SoundClass { kick, snare, clap, hat, cymbal, tom, percussion, drums, bass, voice, instrument, effect };
// The words that searches, corrections and clients use, in the order of the values.
inline constexpr std::array<std::string_view, 3> sound_family_names{"percussive", "tonal", "noise"};
inline constexpr std::array<std::string_view, 12> sound_class_names{"kick", "snare", "clap", "hat", "cymbal", "tom", "percussion", "drums", "bass", "voice", "instrument", "effect"};
// Empty for an effect, which can be of any family.
std::optional<SoundFamily> family_of(SoundClass) noexcept;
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
    std::optional<Tag<SoundFamily>> family{};
    std::optional<Tag<SoundClass>> source{};
    std::optional<Tag<SoundRoot>> root{};
    std::optional<Tag<SoundKey>> key{};
    std::optional<Tag<SoundTempo>> tempo{};
    bool operator==(const SoundTags&) const = default;
};

// `name` can hold folders. Words such as `loop`, `kick`, `92bpm` and `F#min` in it count as evidence.
SoundTags tag_sound(const SampleView&, std::string_view name, std::span<const double> tempo_hints, std::stop_token = {});

// A key written as `Am`, `F#min`, `Bb major` or `C`, where a tonic alone is major. Empty for any other text.
std::optional<MusicalKey> parse_musical_key(std::string_view);

} // namespace kj
