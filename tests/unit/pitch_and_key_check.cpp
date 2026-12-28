#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/queries.hpp>
#include <kj/session.hpp>

#include "dsp/pitch.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;

// Generates an N-voice detuned sawtooth unison (band-limited to Nyquist) at the given MIDI pitch,
// total spread in cents across voices, optional harmonic rolloff exponent (1.0 = plain saw, 0.4 = bright hoover)
// and optional chorus LFO pitch wobble in cents.
std::vector<float> detuned_saw(int voices, double midi_pitch, double spread_cents, unsigned rate, double seconds = 0.6,
                               double rolloff = 1.0, double wobble_cents = 0.0) {
    const auto frames = static_cast<std::size_t>(std::ceil(seconds * rate));
    std::vector<float> audio(frames, 0.0f);
    const double base_hz = 440.0 * std::exp2((midi_pitch - 69.0) / 12.0);
    std::vector<double> phases(static_cast<std::size_t>(voices));
    std::vector<double> offsets(static_cast<std::size_t>(voices));
    for (int v = 0; v < voices; ++v) {
        const double frac = voices > 1 ? (2.0 * v / (voices - 1) - 1.0) : 0.0;
        offsets[static_cast<std::size_t>(v)] = frac * (spread_cents * 0.5);
        phases[static_cast<std::size_t>(v)] = 2.0 * std::numbers::pi * std::fmod(0.37 * (v + 1) * (v + 2), 1.0);
    }
    const double gain = 0.5 / static_cast<double>(voices);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        double sample = 0.0;
        for (int v = 0; v < voices; ++v) {
            const auto idx = static_cast<std::size_t>(v);
            const double lfo = wobble_cents * std::sin(2.0 * std::numbers::pi * (3.7 + 0.6 * v) * t + static_cast<double>(v));
            const double hz = base_hz * std::exp2((offsets[idx] + lfo) / 1200.0);
            phases[idx] += 2.0 * std::numbers::pi * hz / rate;
            double voice_sum = 0.0;
            for (int h = 1; h <= 24 && h * hz < rate * 0.45; ++h)
                voice_sum += std::sin(h * phases[idx]) / std::pow(static_cast<double>(h), rolloff);
            sample += voice_sum;
        }
        audio[i] = static_cast<float>(gain * sample);
    }
    return audio;
}

std::vector<float> sine_tone(double hz, unsigned rate, double seconds = 0.5) {
    const auto frames = static_cast<std::size_t>(std::ceil(seconds * rate));
    std::vector<float> audio(frames);
    for (std::size_t i = 0; i < frames; ++i)
        audio[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    return audio;
}

std::vector<float> white_noise(unsigned rate, double seconds = 0.6, std::uint32_t seed = 42) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dist(-0.4f, 0.4f);
    std::vector<float> audio(static_cast<std::size_t>(std::ceil(seconds * rate)));
    for (auto& s : audio) s = dist(rng);
    return audio;
}

// Single-pole low-pass filtered noise: strong lag-0 autocorrelation lobe, but aperiodic (must still be rejected).
std::vector<float> lowpass_noise(unsigned rate, double cutoff_hz, double seconds = 0.6) {
    auto audio = white_noise(rate, seconds, 99);
    const double alpha = std::clamp(2.0 * std::numbers::pi * cutoff_hz / rate, 0.001, 0.99);
    double y = 0.0;
    for (auto& s : audio) {
        y += alpha * (static_cast<double>(s) - y);
        s = static_cast<float>(y * 4.0);
    }
    return audio;
}

std::shared_ptr<const AudioAssetContent> make_asset(const std::vector<float>& audio, unsigned rate) {
    return AssetMedia::create(rate, 1, audio);
}

std::string notes_outside_json(const Project& project, const DeviceCatalog& devices, TrackId track,
                               std::string_view key, std::string_view scale, std::size_t offset = 0,
                               std::size_t limit = device_page_limit) {
    std::ostringstream out;
    write_notes_outside_key(out, project, devices, track, key, scale, offset, limit);
    return out.str();
}

} // namespace

TEST_CASE("Detuned saws give right or uncertain pitch and never a confident wrong one; noise and silence fail",
          "[audio][sampler]") {
    int total_cases = 0;
    int right_confident = 0;
    int right_uncertain = 0;
    int wrong_uncertain = 0;
    int wrong_confident = 0;
    int none_count = 0;

    for (const unsigned rate : {22'050u, 44'100u, 48'000u, 96'000u}) {
        for (const int voices : {3, 4, 5, 6, 7}) {
            for (const int midi : {45, 57, 64, 72}) {
                // Plain saws (low/medium detune) and bright chorused hoover saws (heavy detune).
                for (const auto& [spread_cents, rolloff, wobble] :
                     {std::tuple{15.0, 1.0, 0.0}, std::tuple{45.0, 1.0, 0.0},
                      std::tuple{70.0, 0.45, 18.0}, std::tuple{110.0, 0.35, 30.0}}) {
                    ++total_cases;
                    const auto audio = detuned_saw(voices, static_cast<double>(midi), spread_cents, rate, 0.5, rolloff, wobble);
                    const ResolvedAudioAsset asset{"sample", rate, 1, audio, {}};
                    const auto est = native::dsp::detect_pitch_estimate(asset, 0, audio.size());
                    if (!est) {
                        ++none_count;
                        continue;
                    }
                    const int detected_midi = static_cast<int>(std::lround(69.0 + 12.0 * std::log2(est->frequency / 440.0)));
                    const bool right = detected_midi == midi;
                    if (est->uncertain) {
                        CHECK(est->confidence < 0.50);
                        if (right) ++right_uncertain;
                        else ++wrong_uncertain;
                    } else {
                        if (right) {
                            ++right_confident;
                        } else {
                            ++wrong_confident;
                            CAPTURE(rate, voices, midi, spread_cents, rolloff, wobble, detected_midi, est->frequency, est->confidence);
                            FAIL_CHECK("Confident wrong pitch on detuned saw");
                        }
                    }
                }
            }
        }
    }

    std::cout << "Detuned saw matrix (" << total_cases << " cases): right_confident=" << right_confident
              << " right_uncertain=" << right_uncertain
              << " wrong_uncertain=" << wrong_uncertain
              << " wrong_confident=" << wrong_confident
              << " none=" << none_count << '\n';
    CHECK(wrong_confident == 0);
    CHECK(right_confident + right_uncertain > total_cases * 8 / 10);
    CHECK(right_uncertain > 0); // Thick detuned saws must actually exercise the uncertain path.

    // Noise (white and low-pass filtered) and silence must still return nothing.
    for (const unsigned rate : {22'050u, 44'100u, 48'000u}) {
        const auto wn = white_noise(rate);
        CHECK_FALSE(native::dsp::detect_pitch_estimate({"sample", rate, 1, wn, {}}, 0, wn.size()).has_value());
        const auto lpn = lowpass_noise(rate, 250.0);
        CHECK_FALSE(native::dsp::detect_pitch_estimate({"sample", rate, 1, lpn, {}}, 0, lpn.size()).has_value());
        const std::vector<float> silent(rate / 2, 0.0f);
        CHECK_FALSE(native::dsp::detect_pitch_estimate({"sample", rate, 1, silent, {}}, 0, silent.size()).has_value());
    }
}

TEST_CASE("Uncertain root requires explicit opt-in in match-root and is ignored by strict callers", "[audio][sampler]") {
    constexpr unsigned rate = 44'100;
    // A bright, chorused 7-voice detuned hoover at A3 (MIDI 57, 220 Hz) that fails strict detection and triggers the uncertain candidate.
    std::vector<float> thick;
    for (const auto& [spread, rolloff, wobble] :
         {std::tuple{70.0, 0.45, 18.0}, std::tuple{90.0, 0.35, 25.0}, std::tuple{110.0, 0.30, 30.0}}) {
        auto candidate = detuned_saw(7, 57.0, spread, rate, 0.6, rolloff, wobble);
        const ResolvedAudioAsset view{"sample", rate, 1, candidate, {}};
        const auto strict = native::dsp::detect_pitch(view, 0, candidate.size());
        const auto est = native::dsp::detect_pitch_estimate(view, 0, candidate.size());
        if (!strict && est && est->uncertain) {
            thick = std::move(candidate);
            break;
        }
    }
    REQUIRE_FALSE(thick.empty());

    const auto devices = make_application_devices();
    const auto content = make_asset(thick, rate);
    Project project{"Detuned", 120'000, 10, {}};
    project.next_asset_id = 10;
    project.assets.push_back({{1}, "Hoover", content->metadata(), content});

    // Sampler track with the thick detuned sound bound.
    auto sampler_state = devices.defaults("kj.sampler");
    sampler_state.audio_bindings.push_back({"sample", {1}});
    project.tracks.push_back({{2}, "HooverTrack", {}, sampler_state});

    // detect-root returns the uncertain candidate with uncertain=true and low confidence.
    std::ostringstream query_out;
    write_device_query(query_out, project, devices, 2, 0, "detect-root", "none");
    CHECK(query_out.str().find("\"uncertain\":true") != std::string::npos);
    CHECK(query_out.str().find("\"note\":57,") != std::string::npos);

    // match-root with default ("none") refuses uncertain candidates.
    const auto parse_batch = [](std::string text) {
        std::istringstream input(std::move(text));
        return read_batch(input);
    };
    Session session(project, devices);
    const auto base = session.snapshot().revision;
    CHECK_THROWS_AS(session.preview(base, parse_batch("KJ-EDIT 1\ndevices.invoke 2 \"match-root\" \"none\"\n")), Error);

    // match-root with allow-uncertain=i:1 accepts the uncertain candidate and sets root.
    const auto committed = session.commit(base, parse_batch("KJ-EDIT 1\ndevices.invoke 2 \"match-root\" \"allow-uncertain=i:1\"\n"));
    const auto found_track = std::ranges::find(committed.state.project->tracks, TrackId{2}, &Track::id);
    REQUIRE(found_track != committed.state.project->tracks.end());
    const auto* root = device_value(found_track->instrument, "root");
    REQUIRE(root != nullptr);
    CHECK(std::get<std::int32_t>(*root) == 57);

    // Strict caller 1: Sampler from_audio does NOT accept uncertain pitches (keeps default root and notes it in left_out).
    const auto* sampler_provider = devices.find("kj.sampler");
    REQUIRE(sampler_provider != nullptr);
    REQUIRE(sampler_provider->from_audio.has_value());
    const AudioSelection sel{{"sample", rate, 1, content->samples(), content}, 0, content->metadata().frames};
    const auto made = sampler_provider->from_audio->make(devices.defaults("kj.sampler"), sel);
    CHECK_FALSE(made.root.has_value());
    CHECK(std::ranges::any_of(made.left_out, [](const auto& item) { return item.what == "root note"; }));

    // Strict caller 2: Drum detect-pitch still rejects uncertain pitches.
    auto drum_state = devices.defaults("kj.drum");
    drum_state.audio_bindings.push_back({"sample", {1}});
    project.tracks.push_back({{3}, "DrumTrack", {}, drum_state});
    std::ostringstream drum_out;
    CHECK_THROWS_AS(write_device_query(drum_out, project, devices, 3, 0, "detect-pitch", "none"), Error);

    // Noise still fails detect-root.
    const auto noise_content = make_asset(white_noise(rate), rate);
    project.assets.push_back({{4}, "Noise", noise_content->metadata(), noise_content});
    auto noise_sampler = devices.defaults("kj.sampler");
    noise_sampler.audio_bindings.push_back({"sample", {4}});
    project.tracks.push_back({{5}, "NoiseTrack", {}, noise_sampler});
    std::ostringstream noise_out;
    CHECK_THROWS_AS(write_device_query(noise_out, project, devices, 5, 0, "detect-root", "none"), Error);
}

TEST_CASE("Notes outside key reports heard F sharp for A sample played three semitones down in A minor",
          "[audio][sampler][contract]") {
    constexpr unsigned rate = 44'100;
    const auto devices = make_application_devices();
    const auto a4 = make_asset(sine_tone(440.0, rate, 0.5), rate);

    Project project{"KeyCheck", 120'000, 100, {}};
    project.assets.push_back({{1}, "VocalA4", a4->metadata(), a4});

    // Case 1: Sample recorded at A4 (69), root=69 (A4), written note played 3 semitones down (66 = F#4) plus A4 (69).
    auto s1 = devices.defaults("kj.sampler");
    s1.audio_bindings.push_back({"sample", {1}});
    std::ranges::find(s1.parameters, "root", &DeviceParameter::id)->value = std::int32_t{69};
    project.sources.push_back({{14}, "Src1", {3840}, {{{12}, {{0}, {480}, 69, 100}}, {{13}, {{960}, {480}, 66, 100}}}});
    Track t1{{10}, "VocalDirect", {}, s1};
    t1.clips.push_back({{11}, "C1", {0}, {3840}, {14}});
    project.tracks.push_back(t1);

    const auto out1 = notes_outside_json(project, devices, {10}, "A", "minor");
    CHECK(out1.find("\"mapped\":true") != std::string::npos);
    CHECK(out1.find("\"checkedNotes\":2,\"total\":1,") != std::string::npos);
    CHECK(out1.find("\"positionTicks\":960,\"bar\":1,\"beat\":2,\"beatTick\":0") != std::string::npos);
    CHECK(out1.find("\"writtenNote\":66,\"writtenName\":\"F#4\",\"heardNote\":66,\"heardName\":\"F#4\",\"heardCents\":0") !=
          std::string::npos);

    // Case 2: Sample recorded at A4 (69), root=69, Transpose = -3 semitones, written note is A4 (69) -> heard F#4 (66)!
    auto s2 = s1;
    std::ranges::find(s2.parameters, "tune", &DeviceParameter::id)->value = std::int32_t{-3};
    project.sources.push_back({{24}, "Src2", {3840}, {{{22}, {{1920}, {480}, 69, 100}}}});
    Track t2{{20}, "VocalTransposed", {}, s2};
    t2.clips.push_back({{21}, "C2", {0}, {3840}, {24}});
    project.tracks.push_back(t2);

    const auto out2 = notes_outside_json(project, devices, {20}, "A", "minor");
    CHECK(out2.find("\"mapped\":true") != std::string::npos);
    CHECK(out2.find("\"total\":1,") != std::string::npos);
    CHECK(out2.find("\"writtenNote\":69,\"writtenName\":\"A4\",\"heardNote\":66,\"heardName\":\"F#4\",\"heardCents\":0") !=
          std::string::npos);

    // Case 3: Sample recorded at A4 (69), default root=60 (C4), written note A3 (57, 3 st below C4) -> heard F#4 (66)!
    auto s3 = devices.defaults("kj.sampler");
    s3.audio_bindings.push_back({"sample", {1}});
    project.sources.push_back({{34}, "Src3", {3840}, {{{32}, {{0}, {480}, 57, 100}}}});
    Track t3{{30}, "VocalDefaultRoot", {}, s3};
    t3.clips.push_back({{31}, "C3", {0}, {3840}, {34}});
    project.tracks.push_back(t3);

    const auto out3 = notes_outside_json(project, devices, {30}, "A", "minor");
    CHECK(out3.find("\"writtenNote\":57,\"writtenName\":\"A3\",\"heardNote\":66,\"heardName\":\"F#4\",\"heardCents\":0") !=
          std::string::npos);

    // Case 4: Fine tuning (+60 cents on G4 = 67 -> heard G#4 = 68 with -40 cents, outside A minor).
    auto s4 = s1;
    std::ranges::find(s4.parameters, "fine", &DeviceParameter::id)->value = std::int32_t{60};
    project.sources.push_back({{44}, "Src4", {3840}, {{{42}, {{0}, {480}, 67, 100}}}});
    Track t4{{40}, "VocalFine", {}, s4};
    t4.clips.push_back({{41}, "C4", {0}, {3840}, {44}});
    project.tracks.push_back(t4);

    const auto out4 = notes_outside_json(project, devices, {40}, "A", "minor");
    CHECK(out4.find("\"writtenNote\":67,\"writtenName\":\"G4\",\"heardNote\":68,\"heardName\":\"G#4\",\"heardCents\":-40") !=
          std::string::npos);

    // Case 5: Slices mapped to keys -> must report mapped=false with a reason instead of guessing.
    auto s5 = s1;
    std::ranges::find(s5.parameters, "slices", &DeviceParameter::id)->value = std::int32_t{4};
    project.tracks.push_back({{50}, "Sliced", {}, s5});
    const auto out5 = notes_outside_json(project, devices, {50}, "A", "minor");
    CHECK(out5.find("\"mapped\":false") != std::string::npos);
    CHECK(out5.find("\"reason\":\"Slices are mapped to keys") != std::string::npos);

    // Case 6: Follow Keyboard off (keytrack=false) + tune=-3 -> every written note hears F#4 (66).
    auto s6 = s2;
    std::ranges::find(s6.parameters, "keytrack", &DeviceParameter::id)->value = false;
    project.sources.push_back({{64}, "Src6", {3840}, {{{62}, {{0}, {480}, 60, 100}}, {{63}, {{480}, {480}, 72, 100}}}});
    Track t6{{60}, "FixedPitch", {}, s6};
    t6.clips.push_back({{61}, "C6", {0}, {3840}, {64}});
    project.tracks.push_back(t6);
    const auto out6 = notes_outside_json(project, devices, {60}, "A", "minor");
    CHECK(out6.find("\"followsKeyboard\":false") != std::string::npos);
    CHECK(out6.find("\"total\":2,") != std::string::npos);

    // Case 7: Pattern placements + paging + read_project("notes_outside_key") via Poly Synth (written_pitch).
    auto synth = devices.defaults("kj.poly-synth");
    Track t7{{70}, "Synth", {}, synth};
    project.tracks.push_back(t7);
    project.sources.push_back({{71}, "PatSrc", {3840}, {{{72}, {{0}, {480}, 61, 100}}, {{73}, {{480}, {480}, 63, 100}}, {{74}, {{960}, {480}, 66, 100}}}});
    project.patterns.push_back({{75}, "P1", {3840}, {{{76}, "L1", {70}, {71}}}});
    project.pattern_placements.push_back({{77}, {75}, {3840}});

    const auto p0 = notes_outside_json(project, devices, {70}, "A", "minor", 0, 2);
    CHECK(p0.find("\"checkedNotes\":3,\"total\":3,\"offset\":0,\"nextOffset\":2,") != std::string::npos);
    CHECK(p0.find("\"sourceKind\":\"pattern\",\"containerId\":\"77\"") != std::string::npos);
    const auto p1 = notes_outside_json(project, devices, {70}, "A", "minor", 2, 2);
    CHECK(p1.find("\"checkedNotes\":3,\"total\":3,\"offset\":2,\"nextOffset\":null,") != std::string::npos);
    CHECK(p1.find("\"heardNote\":66,\"heardName\":\"F#4\"") != std::string::npos);

    // Also verify read_project("notes_outside_key") works cleanly.
    const auto val = read_project("notes_outside_key", project, devices,
                                  {{"track", Value{std::uint64_t{10}}}, {"key", Value{std::string("A")}}, {"scale", Value{std::string("minor")}}});
    std::ostringstream client_out;
    write_client_json(client_out, val);
    CHECK(client_out.str().find("\"heardName\":\"F#4\"") != std::string::npos);
}
