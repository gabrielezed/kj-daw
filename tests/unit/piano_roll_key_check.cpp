#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/key_check.hpp>
#include <kj/queries.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <numbers>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;

std::vector<float> sine_tone(double hz, unsigned rate, double seconds = 0.5) {
    const auto frames = static_cast<std::size_t>(std::ceil(seconds * rate));
    std::vector<float> audio(frames);
    for (std::size_t i = 0; i < frames; ++i)
        audio[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    return audio;
}

std::shared_ptr<const AudioAssetContent> make_asset(const std::vector<float>& audio, unsigned rate) {
    return AssetMedia::create(rate, 1, audio);
}

std::vector<float> detuned_hoover(double midi_pitch, unsigned rate) {
    const auto frames = static_cast<std::size_t>(std::ceil(0.6 * rate));
    std::vector<float> audio(frames, 0.0f);
    const double base_hz = 440.0 * std::exp2((midi_pitch - 69.0) / 12.0);
    constexpr int voices = 7;
    std::vector<double> phases(voices), offsets(voices);
    for (int v = 0; v < voices; ++v) {
        const double frac = 2.0 * v / (voices - 1) - 1.0;
        offsets[static_cast<std::size_t>(v)] = frac * 55.0;
        phases[static_cast<std::size_t>(v)] = 2.0 * std::numbers::pi * std::fmod(0.37 * (v + 1) * (v + 2), 1.0);
    }
    const double gain = 0.5 / voices;
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        double sample = 0.0;
        for (int v = 0; v < voices; ++v) {
            const auto idx = static_cast<std::size_t>(v);
            const double lfo = 30.0 * std::sin(2.0 * std::numbers::pi * (3.7 + 0.6 * v) * t + static_cast<double>(v));
            const double hz = base_hz * std::exp2((offsets[idx] + lfo) / 1200.0);
            phases[idx] += 2.0 * std::numbers::pi * hz / rate;
            double voice_sum = 0.0;
            for (int h = 1; h <= 24 && h * hz < rate * 0.45; ++h)
                voice_sum += std::sin(h * phases[idx]) / std::pow(static_cast<double>(h), 0.30);
            sample += voice_sum;
        }
        audio[i] = static_cast<float>(gain * sample);
    }
    return audio;
}

std::set<unsigned> query_outside_pitches(const Project& project, const DeviceCatalog& devices, TrackId track,
                                         std::string_view key, std::string_view scale) {
    const auto answer = read_project("notes_outside_key", project, devices,
                                     {{"track", {track.value}}, {"key", {std::string(key)}}, {"scale", {std::string(scale)}}});
    const auto& obj = std::get<ValueMap>(answer.data);
    const auto* items_val = find_value(obj, "items");
    REQUIRE(items_val != nullptr);
    const auto& items = std::get<ValueList>(items_val->data);
    std::set<unsigned> result;
    for (const auto& entry : items) {
        const auto& row = std::get<ValueMap>(entry.data);
        const auto* written = find_value(row, "writtenNote");
        REQUIRE(written != nullptr);
        result.insert(static_cast<unsigned>(std::get<std::int64_t>(written->data)));
    }
    return result;
}

} // namespace

TEST_CASE("Piano Roll key check matches notes_outside_key for every MIDI pitch 0..127", "[unit][contract][sampler]") {
    constexpr unsigned rate = 44'100;
    const auto devices = make_application_devices();
    const auto a4 = make_asset(sine_tone(440.0, rate, 0.5), rate);

    Project project{"PianoRollKeyCheck", 120'000, 1000, {}};
    project.assets.push_back({{1}, "VocalA4", a4->metadata(), a4});

    // Source containing every MIDI pitch from 0 to 127.
    MidiSource all_pitches{{10}, "AllPitches", {128 * ticks_per_quarter}, {}};
    for (unsigned p = 0; p < 128; ++p)
        all_pitches.notes.push_back({{100 + p}, {{static_cast<std::int64_t>(p) * ticks_per_quarter}, {ticks_per_quarter}, p, 100}});
    project.sources.push_back(all_pitches);

    // Track 1: Sampler with A4 sample, root=69 (A4), tune=-3 (3 semitones down: written A4 -> heard F#4).
    auto sampler_down = devices.defaults("kj.sampler");
    sampler_down.audio_bindings.push_back({"sample", {1}});
    for (auto& param : sampler_down.parameters) {
        if (param.id == "root") param.value = std::int32_t{69};
        if (param.id == "tune") param.value = std::int32_t{-3};
    }
    Track t1{{1}, "VocalDown3", {}, sampler_down};
    t1.clips.push_back({{20}, "Clip1", {0}, {128 * ticks_per_quarter}, {10}});
    project.tracks.push_back(std::move(t1));

    // Track 2: Poly Synth (written_pitch = true, 0 semitones offset) sharing the exact same source.
    Track t2{{2}, "Synth", {}, devices.defaults("kj.poly-synth")};
    t2.clips.push_back({{21}, "Clip2", {0}, {128 * ticks_per_quarter}, {10}});
    project.tracks.push_back(std::move(t2));

    // Track 3: Sampler with keytrack=false (every written key plays the same pitched sample).
    auto sampler_fixed = sampler_down;
    for (auto& param : sampler_fixed.parameters)
        if (param.id == "keytrack") param.value = false;
    Track t3{{3}, "VocalFixed", {}, sampler_fixed};
    t3.clips.push_back({{22}, "Clip3", {0}, {128 * ticks_per_quarter}, {10}});
    project.tracks.push_back(std::move(t3));

    // Acceptance: sample with root A, played 3 semitones down with A minor chosen -> written A4 (69) is marked outside, heard F#4 (66).
    const auto a_minor = make_key_signature("A", "minor");
    const auto mapping_down = track_pitch_mapping(project, devices, project.tracks[0]);
    REQUIRE(mapping_down.fixed);
    REQUIRE(mapping_down.follows_keyboard);
    CHECK_FALSE(mapping_down.uncertain);

    const auto written_a4 = check_pitch_in_key(mapping_down, a_minor, 69);
    CHECK(written_a4.heard_note == 66);
    CHECK(midi_note_name(written_a4.heard_note) == "F#4");
    CHECK_FALSE(written_a4.in_key);

    // Same shared source on Track 2 (Poly Synth): written A4 (69) sounds A4 and is inside A minor.
    const auto mapping_synth = track_pitch_mapping(project, devices, project.tracks[1]);
    REQUIRE(mapping_synth.fixed);
    const auto synth_a4 = check_pitch_in_key(mapping_synth, a_minor, 69);
    CHECK(synth_a4.heard_note == 69);
    CHECK(synth_a4.in_key);

    // Compare check_pitch_in_key against write_notes_outside_key for every pitch 0..127 across tracks and scales.
    for (const std::size_t track_index : {std::size_t{0}, std::size_t{1}, std::size_t{2}}) {
        const auto& track = project.tracks[track_index];
        const auto mapping = track_pitch_mapping(project, devices, track);
        REQUIRE(mapping.fixed);
        for (const auto& scale_def : key_scales) {
            const auto sig = make_key_signature("A", scale_def.id);
            const auto queried = query_outside_pitches(project, devices, track.id, "A", scale_def.id);
            for (unsigned pitch = 0; pitch < 128; ++pitch) {
                const auto check = check_pitch_in_key(mapping, sig, pitch);
                const bool marked_outside = !check.in_key;
                const bool in_query = queried.contains(pitch);
                const std::string scale_name(scale_def.id);
                CAPTURE(track_index, scale_name, pitch, check.heard_note, marked_outside, in_query);
                CHECK(marked_outside == in_query);
            }
        }
    }
}

TEST_CASE("Track pitch mapping reports uncertain root and unavailability reasons", "[unit][sampler]") {
    constexpr unsigned rate = 44'100;
    const auto devices = make_application_devices();
    const auto a4 = make_asset(sine_tone(440.0, rate, 0.5), rate);
    const auto hoover = make_asset(detuned_hoover(57.0, rate), rate);

    Project project{"MappingReasons", 120'000, 100, {}};
    project.assets.push_back({{1}, "Tone", a4->metadata(), a4});
    project.assets.push_back({{2}, "Hoover", hoover->metadata(), hoover});

    // 1. Missing sample on Sampler -> fixed=false with reason.
    Track missing_sample{{1}, "Missing", {}, devices.defaults("kj.sampler")};
    const auto m_missing = track_pitch_mapping(project, devices, missing_sample);
    CHECK_FALSE(m_missing.fixed);
    CHECK_FALSE(m_missing.reason.empty());

    // 2. Sliced Sampler -> fixed=false with reason.
    auto sliced = devices.defaults("kj.sampler");
    sliced.audio_bindings.push_back({"sample", {1}});
    for (auto& param : sliced.parameters)
        if (param.id == "slices") param.value = std::int32_t{4};
    Track sliced_track{{2}, "Sliced", {}, sliced};
    const auto m_sliced = track_pitch_mapping(project, devices, sliced_track);
    CHECK_FALSE(m_sliced.fixed);
    CHECK(m_sliced.reason.find("Slices") != std::string::npos);

    // 3. Audio-only track -> fixed=false with reason.
    Track audio_track{{3}, "AudioOnly", {}, DeviceState{std::string(audio_only_type), 1, {}}};
    const auto m_audio = track_pitch_mapping(project, devices, audio_track);
    CHECK_FALSE(m_audio.fixed);
    CHECK_FALSE(m_audio.reason.empty());

    // 4. Drum (no fixed pitch mapping) -> fixed=false with reason.
    Track drum_track{{4}, "Drums", {}, devices.defaults("kj.drum")};
    const auto m_drum = track_pitch_mapping(project, devices, drum_track);
    CHECK_FALSE(m_drum.fixed);
    CHECK_FALSE(m_drum.reason.empty());

    // 5. Uncertain root on thick detuned sound -> fixed=true, uncertain=true.
    auto uncertain_sampler = devices.defaults("kj.sampler");
    uncertain_sampler.audio_bindings.push_back({"sample", {2}});
    Track uncertain_track{{5}, "HooverTrack", {}, uncertain_sampler};
    const auto m_uncertain = track_pitch_mapping(project, devices, uncertain_track);
    REQUIRE(m_uncertain.fixed);
    CHECK(m_uncertain.uncertain);
}
