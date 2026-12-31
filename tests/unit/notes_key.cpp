#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/notes_key.hpp>
#include <kj/queries.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
constexpr std::int64_t bar = 4 * ticks_per_quarter;

std::vector<float> sine_tone(double hz, unsigned rate, double seconds = 0.5) {
    const auto frames = static_cast<std::size_t>(std::ceil(seconds * rate));
    std::vector<float> audio(frames);
    for (std::size_t i = 0; i < frames; ++i)
        audio[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    return audio;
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

void add_chord(MidiSource& src, std::uint64_t& next_id, std::int64_t start, std::int64_t dur, std::initializer_list<unsigned> pitches) {
    for (const unsigned p : pitches) src.notes.push_back({{next_id++}, {{start}, {dur}, p, 100}});
}

std::vector<TimedNote> progression_notes(int tonic, bool minor) {
    // 4-bar progression (8 seconds at 120 BPM): I-IV-V-I (major) or i-iv-V-i (minor).
    std::vector<TimedNote> notes;
    const int base = 60 + tonic;
    const auto chord = [&](double s, double e, std::initializer_list<int> intervals) {
        for (const int iv : intervals) notes.push_back({s, e, base + iv});
    };
    if (!minor) {
        chord(0.0, 2.0, {-12, 0, 4, 7});
        chord(2.0, 4.0, {-7, 5, 9, 12});
        chord(4.0, 6.0, {-5, 7, 11, 14});
        chord(6.0, 8.0, {-12, 0, 4, 7});
    } else {
        chord(0.0, 2.0, {-12, 0, 3, 7});
        chord(2.0, 4.0, {-7, 5, 8, 12});
        chord(4.0, 6.0, {-5, 7, 11, 14});
        chord(6.0, 8.0, {-12, 0, 3, 7});
    }
    return notes;
}

} // namespace

TEST_CASE("analyze_notes_key identifies all 24 major and minor written progressions", "[unit][signal]") {
    int first_place = 0, top_three = 0, wrong = 0;
    for (int tonic = 0; tonic < 12; ++tonic) {
        for (const bool minor : {false, true}) {
            const auto notes = progression_notes(tonic, minor);
            const auto res = analyze_notes_key(notes, 8.0);
            REQUIRE(res.candidates.size() == 6);
            const auto want_scale = minor ? SampleScale::minor : SampleScale::major;
            int rank = -1;
            for (std::size_t i = 0; i < res.candidates.size(); ++i) {
                if (res.candidates[i].tonic == tonic && res.candidates[i].scale == want_scale) {
                    rank = static_cast<int>(i);
                    break;
                }
            }
            if (rank == 0) ++first_place;
            if (rank >= 0 && rank < 3) ++top_three;
            else ++wrong;
        }
    }
    std::cout << "Written 24-key progression matrix: first=" << first_place << "/24 top3=" << top_three << "/24 wrong=" << wrong << '\n';
    CHECK(first_place == 24);
    CHECK(top_three == 24);
    CHECK(wrong == 0);
}

TEST_CASE("notes_key handles relative keys, key changes, long note clipping, and track exclusion rules", "[unit][contract]") {
    constexpr unsigned rate = 44'100;
    const auto devices = make_application_devices();
    const auto a4 = AssetMedia::create(rate, 1, sine_tone(440.0, rate, 0.5));
    const auto hoover = AssetMedia::create(rate, 1, detuned_hoover(57.0, rate));

    Project project{"NotesKeyTest", 120'000, 1000, {}};
    project.assets.push_back({{1}, "VocalA4", a4->metadata(), a4});
    project.assets.push_back({{2}, "Hoover", hoover->metadata(), hoover});
    project.markers.push_back({{1}, "DropA", {0}, {4 * bar}});
    project.markers.push_back({{2}, "Modulation", {4 * bar}, {8 * bar}});

    // 1. F# minor section (bars 1-4): F#m - Bm - C# - F#m on Poly Synth.
    std::uint64_t nid = 100;
    MidiSource fs_minor{{10}, "FsMinor", {4 * bar}, {}};
    add_chord(fs_minor, nid, 0 * bar, bar, {54, 66, 69, 73});      // F#m
    add_chord(fs_minor, nid, 1 * bar, bar, {59, 71, 74, 78});      // Bm
    add_chord(fs_minor, nid, 2 * bar, bar, {61, 73, 77, 80});      // C#
    add_chord(fs_minor, nid, 3 * bar, bar, {54, 66, 69, 73});      // F#m
    project.sources.push_back(fs_minor);

    // 2. Two halves in different keys (bars 5-12): 4 bars in C major (8s), then 4 bars in F# major (8s).
    MidiSource mod_src{{11}, "ModSrc", {8 * bar}, {}};
    for (int r = 0; r < 2; ++r) {
        add_chord(mod_src, nid, (r * 2 + 0) * bar, bar, {48, 60, 64, 67}); // C
        add_chord(mod_src, nid, (r * 2 + 1) * bar, bar, {55, 67, 71, 74}); // G
    }
    for (int r = 0; r < 2; ++r) {
        add_chord(mod_src, nid, (4 + r * 2 + 0) * bar, bar, {54, 66, 70, 73}); // F#
        add_chord(mod_src, nid, (4 + r * 2 + 1) * bar, bar, {61, 73, 77, 80}); // C#
    }
    project.sources.push_back(mod_src);

    Track synth{{1}, "Synth", {}, devices.defaults("kj.poly-synth")};
    synth.clips.push_back({{20}, "DropClip", {0}, {4 * bar}, {10}});
    synth.clips.push_back({{21}, "ModClip", {4 * bar}, {8 * bar}, {11}});
    project.tracks.push_back(synth);

    // Track 2: Drum (excluded: no fixed pitch mapping).
    Track drums{{2}, "Drums", {}, devices.defaults("kj.drum")};
    drums.clips.push_back({{22}, "DrumClip", {0}, {4 * bar}, {10}});
    project.tracks.push_back(drums);

    // Track 3: Muted Poly Synth (excluded: muted). Solo on Synth must NOT exclude other unmuted tracks.
    Track muted_track{{3}, "MutedPad", {}, devices.defaults("kj.poly-synth")};
    muted_track.mix.mute = true;
    muted_track.clips.push_back({{23}, "MutedClip", {0}, {4 * bar}, {10}});
    project.tracks.push_back(muted_track);

    // Track 4: Audio-only track (excluded).
    Track audio_track{{4}, "AudioOnly", {}, DeviceState{std::string(audio_only_type), 1, {}}};
    project.tracks.push_back(audio_track);

    // Track 5: Sampler with keytrack=false (excluded: does not follow keyboard).
    auto fixed_sampler = devices.defaults("kj.sampler");
    fixed_sampler.audio_bindings.push_back({"sample", {1}});
    for (auto& p : fixed_sampler.parameters)
        if (p.id == "keytrack") p.value = false;
    Track no_keytrack{{5}, "FixedSampler", {}, fixed_sampler};
    no_keytrack.clips.push_back({{24}, "FixedClip", {0}, {4 * bar}, {10}});
    project.tracks.push_back(no_keytrack);

    // Track 6: Sampler with uncertain root (excluded by default, included when explicitly named).
    auto unc_sampler = devices.defaults("kj.sampler");
    unc_sampler.audio_bindings.push_back({"sample", {2}});
    Track unc_track{{6}, "UncertainHoover", {}, unc_sampler};
    unc_track.clips.push_back({{25}, "HooverClip", {0}, {4 * bar}, {10}});
    project.tracks.push_back(unc_track);

    // Check DropA section: F# minor first, relative major (A major) present, non-pitched tracks excluded.
    project.tracks[0].mix.solo = true; // Solo must be ignored.
    const auto drop = analyze_project_notes_key(project, devices, {}, "DropA");
    REQUIRE(drop.section_name == "DropA");
    REQUIRE(drop.analysis.candidates.size() == 6);
    CHECK(drop.analysis.candidates.front().tonic == 6);
    CHECK(drop.analysis.candidates.front().scale == SampleScale::minor);
    const bool has_relative_major = std::ranges::any_of(drop.analysis.candidates, [](const SampleKey& k) {
        return k.tonic == 9 && k.scale == SampleScale::major;
    });
    CHECK(has_relative_major);
    CHECK(drop.tracks_counted.size() == 1);
    CHECK(drop.tracks_counted.front().id == TrackId{1});
    CHECK(drop.tracks_excluded.size() == 5);

    // Drums-only track selection -> empty candidates with reason.
    const std::array drum_only{TrackId{2}};
    const auto drums_res = analyze_project_notes_key(project, devices, {}, "DropA", drum_only);
    CHECK(drums_res.analysis.candidates.empty());
    REQUIRE(drums_res.tracks_excluded.size() == 1);
    CHECK_FALSE(drums_res.tracks_excluded.front().reason.empty());

    // Explicitly naming the uncertain Sampler track includes it.
    const std::array unc_only{TrackId{6}};
    const auto unc_res = analyze_project_notes_key(project, devices, {}, "DropA", unc_only);
    REQUIRE(unc_res.tracks_counted.size() == 1);
    CHECK(unc_res.tracks_counted.front().id == TrackId{6});
    CHECK(unc_res.tracks_counted.front().uncertain);

    // Two halves in different keys -> must be ambiguous and report key changes.
    const auto mod = analyze_project_notes_key(project, devices, {}, "Modulation");
    CHECK(mod.analysis.ambiguous);
    CHECK(mod.analysis.sections.size() >= 2);

    // A minor and C major sharing the exact same white-key pitch classes (Am - F - C - G) -> ambiguous or both near top.
    std::vector<TimedNote> white_keys;
    const auto add_white = [&](double s, double e, std::initializer_list<int> pitches) {
        for (const int p : pitches) white_keys.push_back({s, e, p});
    };
    add_white(0.0, 2.0, {45, 57, 60, 64}); // Am
    add_white(2.0, 4.0, {41, 53, 57, 60}); // F
    add_white(4.0, 6.0, {48, 60, 64, 67}); // C
    add_white(6.0, 8.0, {43, 55, 59, 62}); // G
    const auto amb = analyze_notes_key(white_keys, 8.0);
    REQUIRE(amb.candidates.size() >= 3);
    const auto in_top3 = [&](int tonic, SampleScale scale) {
        for (std::size_t i = 0; i < 3; ++i)
            if (amb.candidates[i].tonic == tonic && amb.candidates[i].scale == scale) return true;
        return false;
    };
    CHECK(in_top3(0, SampleScale::major));
    CHECK(in_top3(9, SampleScale::minor));

    // Moving the range edge through a long note changes only its weight.
    Project long_proj{"LongNote", 120'000, 100, {}};
    MidiSource long_src{{1}, "Long", {4 * bar}, {{{10}, {{0}, {4 * bar}, 60, 100}}, {{11}, {{0}, {bar}, 67, 100}}}};
    long_proj.sources.push_back(long_src);
    Track lt{{1}, "Pad", {}, devices.defaults("kj.poly-synth")};
    lt.clips.push_back({{2}, "C", {0}, {4 * bar}, {1}});
    long_proj.tracks.push_back(lt);
    const auto r_short = analyze_project_notes_key(long_proj, devices, NotesTickRange{{0}, {2 * bar}});
    const auto r_long = analyze_project_notes_key(long_proj, devices, NotesTickRange{{0}, {3 * bar}});
    CHECK(r_long.analysis.pitch_classes[0] > r_short.analysis.pitch_classes[0]); // C weight grew
    CHECK(std::abs(r_long.analysis.pitch_classes[7] - r_short.analysis.pitch_classes[7]) < 1e-9); // G weight unchanged

    // Verify read_project("notes_key") JSON round-trip.
    const auto val = read_project("notes_key", project, devices, {{"section", {std::string("DropA")}}});
    std::ostringstream out;
    write_client_json(out, val);
    CHECK(out.str().find("\"F# minor\"") != std::string::npos);
    CHECK(out.str().find("\"tracksCounted\"") != std::string::npos);
    CHECK(out.str().find("\"tracksExcluded\"") != std::string::npos);
}

TEST_CASE("notes_key measures 16 Samplers and caches mappings across sections", "[unit][sampler]") {
    constexpr unsigned rate = 44'100;
    const auto devices = make_application_devices();
    const auto a4 = AssetMedia::create(rate, 1, sine_tone(440.0, rate, 0.5));

    Project project{"SixteenSamplers", 120'000, 1000, {}};
    project.assets.push_back({{1}, "A4", a4->metadata(), a4});
    project.sources.push_back({{10}, "Notes", {2 * bar},
                               {{{1}, {{0}, {bar}, 60, 100}}, {{2}, {{bar}, {bar}, 67, 100}}}});
    for (std::uint64_t i = 1; i <= 16; ++i) {
        auto s = devices.defaults("kj.sampler");
        s.audio_bindings.push_back({"sample", {1}});
        Track t{{i}, "Sampler " + std::to_string(i), {}, s};
        t.clips.push_back({{100 + i}, "Clip", {0}, {2 * bar}, {10}});
        project.tracks.push_back(std::move(t));
    }
    TrackPitchMapCache cache;
    const auto t0 = std::chrono::steady_clock::now();
    const auto first = analyze_project_notes_key(project, devices, NotesTickRange{{0}, {bar}}, {}, {}, {}, &cache);
    const auto t1 = std::chrono::steady_clock::now();
    const auto second = analyze_project_notes_key(project, devices, NotesTickRange{{bar}, {2 * bar}}, {}, {}, {}, &cache);
    const auto t2 = std::chrono::steady_clock::now();
    const auto first_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    const auto cached_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
    std::cout << "notes_key 16 Samplers: cold=" << first_ms << " ms, cached=" << cached_ms << " ms\n";
    CHECK(first.tracks_counted.size() == 16);
    CHECK(second.tracks_counted.size() == 16);
    CHECK(cache.entries.size() == 16);
}
