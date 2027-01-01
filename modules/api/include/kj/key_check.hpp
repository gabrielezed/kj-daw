#pragma once

#include <kj/devices.hpp>
#include <kj/project.hpp>

#include <array>
#include <functional>
#include <string>
#include <string_view>

namespace kj {

inline constexpr std::array<std::string_view, 12> key_tonic_names{
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

struct ScaleDefinition {
    std::string_view id;
    std::string_view label;
};

inline constexpr std::array<ScaleDefinition, 3> key_scales{{
    {"major", "Major"},
    {"minor", "Minor"},
    {"harmonic-minor", "Harmonic Minor"},
}};

// Parses a note name ("C".."B" with optional "#" or "b") into a pitch class 0..11, or throws ErrorCode::invalid.
int parse_key_tonic(std::string_view text);

// Returns the 12-bit pitch-class mask for (tonic, scale) and sets `canonical` to the canonical scale ID,
// or throws ErrorCode::invalid.
unsigned scale_pitch_mask(int tonic, std::string_view scale, std::string_view& canonical);

// Formats a MIDI note number as e.g. "C4", "F#3".
std::string midi_note_name(int midi);

struct KeySignature {
    int tonic{};            // 0 = C .. 11 = B.
    std::string_view scale; // Canonical scale ID ("major", "minor", "harmonic-minor").
    unsigned mask{};        // Bit `pc` is set when pitch class `pc` belongs to the scale.

    std::string label() const {
        return std::string(key_tonic_names[static_cast<std::size_t>(((tonic % 12) + 12) % 12)]) + " " + std::string(scale);
    }
};

KeySignature make_key_signature(std::string_view key, std::string_view scale);
KeySignature make_key_signature(int tonic, std::string_view scale);

// Evaluates the single fixed PitchMapping of an instrument state in `project`.
// `admit`, when set, is called with `reads_audio` before reading bound audio assets.
PitchMapping instrument_pitch_mapping(const Project& project, const DeviceCatalog& devices, const DeviceState& instrument,
                                      const std::function<void(bool reads_audio)>& admit = {});

// Evaluates the single fixed PitchMapping of a track's instrument in `project`.
PitchMapping track_pitch_mapping(const Project& project, const DeviceCatalog& devices, const Track& track,
                                 const std::function<void(bool reads_audio)>& admit = {});

struct PitchKeyCheck {
    int heard_note{};  // Nearest heard MIDI note (A4 = 69).
    int heard_cents{}; // Offset from `heard_note` in cents (-50..50).
    bool in_key{};     // True when the heard pitch class is inside the key.
};

// Given a fixed PitchMapping, a KeySignature and a written MIDI pitch, returns the heard note, cents offset,
// and whether the heard pitch class lies inside the key.
PitchKeyCheck check_pitch_in_key(const PitchMapping& mapping, const KeySignature& key, unsigned written_pitch) noexcept;

} // namespace kj
