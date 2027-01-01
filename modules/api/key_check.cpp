#include <kj/key_check.hpp>

#include <cmath>
#include <span>

namespace kj {

int parse_key_tonic(std::string_view text) {
    if (text.empty() || text.size() > 2)
        throw Error(ErrorCode::invalid, "Key must be a note name from C to B (with optional # or b)");
    const auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; };
    int base = -1;
    switch (upper(text[0])) {
    case 'C': base = 0; break;
    case 'D': base = 2; break;
    case 'E': base = 4; break;
    case 'F': base = 5; break;
    case 'G': base = 7; break;
    case 'A': base = 9; break;
    case 'B': base = 11; break;
    default: throw Error(ErrorCode::invalid, "Key must be a note name from C to B (with optional # or b)");
    }
    if (text.size() == 2) {
        if (text[1] == '#') base = (base + 1) % 12;
        else if (text[1] == 'b' || text[1] == 'B') base = (base + 11) % 12;
        else throw Error(ErrorCode::invalid, "Key must be a note name from C to B (with optional # or b)");
    }
    return base;
}

unsigned scale_pitch_mask(int tonic, std::string_view scale, std::string_view& canonical) {
    constexpr std::array major_steps{0, 2, 4, 5, 7, 9, 11};
    constexpr std::array minor_steps{0, 2, 3, 5, 7, 8, 10};
    constexpr std::array harmonic_minor_steps{0, 2, 3, 5, 7, 8, 11};
    std::span<const int> steps;
    if (scale == "major") steps = major_steps, canonical = "major";
    else if (scale == "minor") steps = minor_steps, canonical = "minor";
    else if (scale == "harmonic-minor") steps = harmonic_minor_steps, canonical = "harmonic-minor";
    else throw Error(ErrorCode::invalid, "Scale must be major, minor or harmonic-minor");
    const int root = ((tonic % 12) + 12) % 12;
    unsigned mask = 0;
    for (const int step : steps) mask |= 1u << ((root + step) % 12);
    return mask;
}

std::string midi_note_name(int midi) {
    const int pc = ((midi % 12) + 12) % 12;
    const int octave = (midi >= 0 ? midi / 12 : (midi - 11) / 12) - 1;
    return std::string(key_tonic_names[static_cast<std::size_t>(pc)]) + std::to_string(octave);
}

KeySignature make_key_signature(std::string_view key, std::string_view scale) {
    return make_key_signature(parse_key_tonic(key), scale);
}

KeySignature make_key_signature(int tonic, std::string_view scale) {
    const int normalized = ((tonic % 12) + 12) % 12;
    std::string_view canonical;
    const unsigned mask = scale_pitch_mask(normalized, scale, canonical);
    return {normalized, canonical, mask};
}

PitchMapping instrument_pitch_mapping(const Project& project, const DeviceCatalog& devices, const DeviceState& instrument,
                                      const std::function<void(bool reads_audio)>& admit) {
    PitchMapping mapping{};
    if (audio_only(instrument)) {
        mapping.reason = "Audio-only track has no instrument";
        return mapping;
    }
    const auto* provider = devices.resolve(instrument);
    if (!provider) throw Error(ErrorCode::missing, "The device provider is unavailable");
    const auto effective = devices.effective(instrument);
    if (provider->pitch_mapping) {
        const bool reads_audio = !provider->audio_bindings.empty();
        if (admit) admit(reads_audio);
        const auto audio = reads_audio ? available_device_audio(project, *provider, effective) : std::vector<ResolvedAudioAsset>{};
        mapping = provider->pitch_mapping(effective, audio);
    } else if (provider->written_pitch && provider->written_pitch(effective)) {
        mapping = {true, true, 0.0, false, {}};
    } else {
        mapping.reason = "This instrument does not declare a fixed pitch mapping for its current settings";
    }
    return mapping;
}

PitchMapping track_pitch_mapping(const Project& project, const DeviceCatalog& devices, const Track& track,
                                 const std::function<void(bool reads_audio)>& admit) {
    return instrument_pitch_mapping(project, devices, track.instrument, admit);
}

PitchKeyCheck check_pitch_in_key(const PitchMapping& mapping, const KeySignature& key, unsigned written_pitch) noexcept {
    const double exact = mapping.follows_keyboard ? static_cast<double>(written_pitch) + mapping.semitones : mapping.semitones;
    const int heard = static_cast<int>(std::lround(exact));
    const int cents = static_cast<int>(std::lround((exact - static_cast<double>(heard)) * 100.0));
    const int pc = ((heard % 12) + 12) % 12;
    return {heard, cents, ((key.mask >> pc) & 1u) != 0};
}

} // namespace kj
