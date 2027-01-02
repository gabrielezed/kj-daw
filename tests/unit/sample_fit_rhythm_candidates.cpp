#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/composition.hpp>
#include <kj/fit.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace kj;
constexpr unsigned rate = 44'100;

void set_param(DeviceState& state, std::string_view id, ParameterValue value) {
    auto it = std::ranges::find(state.parameters, id, &DeviceParameter::id);
    REQUIRE(it != state.parameters.end());
    it->value = std::move(value);
}

std::vector<float> sing_notes(const std::vector<double>& pitches, double beat_sec) {
    std::vector<float> audio(static_cast<std::size_t>(static_cast<double>(pitches.size()) * beat_sec * rate), 0.0f);
    for (std::size_t n = 0; n < pitches.size(); ++n) {
        const auto first = static_cast<std::size_t>(static_cast<double>(n) * beat_sec * rate);
        const auto count = static_cast<std::size_t>(beat_sec * 0.92 * rate);
        const double hz = 440.0 * std::exp2((pitches[n] - 69.0) / 12.0);
        for (std::size_t i = 0; i < count && first + i < audio.size(); ++i) {
            const double t = static_cast<double>(i) / rate;
            double sum = 0.0;
            for (int h = 1; h <= 5; ++h) sum += std::sin(2.0 * std::numbers::pi * h * hz * t) / h;
            const double env = std::min({1.0, t / 0.015, (beat_sec * 0.92 - t) / 0.025});
            audio[first + i] = static_cast<float>(0.22 * sum * env);
        }
    }
    return audio;
}

// Synthesizes a sharp low kick thump (55-140 Hz pitch drop, 90 ms decay).
void add_kick(std::vector<float>& buf, double start_sec, double amp = 0.7) {
    const auto first = static_cast<std::size_t>(std::llround(start_sec * rate));
    const auto len = static_cast<std::size_t>(0.11 * rate);
    double phase = 0.0;
    for (std::size_t i = 0; i < len && first + i < buf.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        const double hz = 55.0 + 95.0 * std::exp(-t / 0.015);
        phase += 2.0 * std::numbers::pi * hz / rate;
        const double env = std::exp(-t / 0.032) * std::min(1.0, t / 0.001);
        buf[first + i] += static_cast<float>(amp * env * std::sin(phase));
    }
}

// Synthesizes a crisp high-frequency hi-hat (high-passed noise above ~5 kHz, 35 ms decay).
void add_hat(std::vector<float>& buf, double start_sec, std::uint32_t seed, double amp = 0.45) {
    const auto first = static_cast<std::size_t>(std::llround(start_sec * rate));
    const auto len = static_cast<std::size_t>(0.045 * rate);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> dist(-1.0, 1.0);
    double prev1 = 0.0, prev2 = 0.0;
    for (std::size_t i = 0; i < len && first + i < buf.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        const double x = dist(rng);
        // Simple 2nd-order differencing emphasizes high frequencies (> 5 kHz).
        const double hp = 0.25 * (x - 2.0 * prev1 + prev2);
        prev2 = prev1;
        prev1 = x;
        const double env = std::exp(-t / 0.014) * std::min(1.0, t / 0.0005);
        buf[first + i] += static_cast<float>(amp * env * hp);
    }
}

// Synthesizes a 2-bar drum loop at 120 BPM (beat = 0.5 s, total = 4.0 s) with configurable swing (50 = straight).
std::vector<float> make_hat_loop(double swing_percent, bool sixteenth, double bpm = 120.0, int bars = 2) {
    const double beat_sec = 60.0 / bpm;
    const int beats = bars * 4;
    std::vector<float> audio(static_cast<std::size_t>(std::ceil(beats * beat_sec * rate)), 0.0f);
    std::uint32_t seed = 100;
    for (int b = 0; b < beats; ++b) {
        if (sixteenth) {
            const double off = 0.5 * (swing_percent / 100.0);
            add_hat(audio, (b + 0.0) * beat_sec, seed++, 0.48);
            add_hat(audio, (b + off) * beat_sec, seed++, 0.36);
            add_hat(audio, (b + 0.5) * beat_sec, seed++, 0.44);
            add_hat(audio, (b + 0.5 + off) * beat_sec, seed++, 0.36);
        } else {
            add_hat(audio, (b + 0.0) * beat_sec, seed++, 0.48);
            add_hat(audio, (b + swing_percent / 100.0) * beat_sec, seed++, 0.40);
        }
    }
    return audio;
}

std::vector<float> make_kick_hat_base(double swing_percent, bool sixteenth, double bpm = 120.0, int bars = 2) {
    const double beat_sec = 60.0 / bpm;
    const int beats = bars * 4;
    auto audio = make_hat_loop(swing_percent, sixteenth, bpm, bars);
    for (int b = 0; b < beats; ++b)
        add_kick(audio, b * beat_sec, 0.72);
    return audio;
}

std::vector<float> make_kick_only(double bpm = 120.0, int bars = 2) {
    const double beat_sec = 60.0 / bpm;
    const int beats = bars * 4;
    std::vector<float> audio(static_cast<std::size_t>(std::ceil(beats * beat_sec * rate)), 0.0f);
    for (int b = 0; b < beats; ++b) add_kick(audio, b * beat_sec, 0.75);
    return audio;
}

} // namespace

TEST_CASE("Wave Synth declares written_pitch conservatively and Drum omits it", "[unit][sample-fit]") {
    const auto devices = make_application_devices();
    const auto* ws = devices.find("kj.wave-synth");
    REQUIRE(ws != nullptr);
    REQUIRE(ws->written_pitch != nullptr);

    // Default Wave Synth (saw at coarse 0, fine 0, no PM, no glide) sounds its written notes.
    const auto clean = devices.defaults("kj.wave-synth");
    CHECK(ws->written_pitch(clean));

    // Silent second oscillator tuned a fifth up does not affect pitch.
    auto silent_fifth = clean;
    set_param(silent_fifth, "osc2-on", true);
    set_param(silent_fifth, "osc2-coarse", std::int32_t{7});
    set_param(silent_fifth, "osc2-level", 0.0);
    CHECK(ws->written_pitch(silent_fifth));

    // Audible oscillator a fifth up must be heard, not read.
    auto audible_fifth = silent_fifth;
    set_param(audible_fifth, "osc2-level", 60.0);
    CHECK_FALSE(ws->written_pitch(audible_fifth));

    // Level-zero modulator with PM still modulates the carrier, so fifth PM must be heard.
    auto pm_fifth = silent_fifth;
    set_param(pm_fifth, "pm-2-1", 10.0);
    CHECK_FALSE(ws->written_pitch(pm_fifth));

    // Strong PM even at unison ratio must be heard, not read.
    auto strong_pm = clean;
    set_param(strong_pm, "osc2-on", true);
    set_param(strong_pm, "osc2-level", 0.0);
    set_param(strong_pm, "pm-2-1", 50.0);
    CHECK_FALSE(ws->written_pitch(strong_pm));

    // Pitch modulation from an envelope in the matrix disqualifies written_pitch.
    auto env_pitch = clean;
    set_param(env_pitch, "mod1-source", std::int32_t{1}); // Env 2
    set_param(env_pitch, "mod1-target", std::int32_t{0}); // All pitch
    set_param(env_pitch, "mod1-amount", 20.0);
    CHECK_FALSE(ws->written_pitch(env_pitch));

    // Glide in Mono mode disqualifies written_pitch.
    auto gliding = clean;
    set_param(gliding, "play-mode", std::int32_t{1}); // Mono
    set_param(gliding, "glide", 60.0);
    CHECK_FALSE(ws->written_pitch(gliding));

    // Solo sub oscillator (-1 oct) or solo -12 st oscillator sounds an octave below: must return false.
    auto sub_only = clean;
    set_param(sub_only, "osc1-level", 0.0);
    set_param(sub_only, "sub-level", 80.0);
    CHECK_FALSE(ws->written_pitch(sub_only));

    auto oct_down_only = clean;
    set_param(oct_down_only, "osc1-coarse", std::int32_t{-12});
    CHECK_FALSE(ws->written_pitch(oct_down_only));

    // Subordinate -1 oct sub alongside stronger coarse=0 osc (as in Round Bass) keeps written_pitch true.
    auto bass_with_sub = clean;
    set_param(bass_with_sub, "osc1-level", 85.0);
    set_param(bass_with_sub, "sub-level", 60.0);
    CHECK(ws->written_pitch(bass_with_sub));

    // User wave lacking a fundamental (only harmonic 3 = twelfth above) must return false; default user wave (sine) stays true.
    auto default_user_wave = clean;
    set_param(default_user_wave, "osc1-wave", std::int32_t{4}); // User (default bank starts with Sine)
    CHECK(ws->written_pitch(default_user_wave));

    const auto set_harmonics = std::ranges::find(ws->operations, "wave-set-harmonics", &DeviceOperation::id);
    REQUIRE(set_harmonics != ws->operations.end());
    const std::vector<DeviceParameter> harmonic_args{
        {"wave", std::int32_t{0}}, {"first", std::int32_t{0}}, {"count", std::int32_t{3}},
        {"a0", 0.0}, {"a1", 0.0}, {"a2", 1.0}, {"a3", 0.0},
        {"a4", 0.0}, {"a5", 0.0}, {"a6", 0.0}, {"a7", 0.0},
    };
    const auto third_harmonic_wave = set_harmonics->mutate(DeviceOperationContext{default_user_wave, {}, harmonic_args});
    CHECK_FALSE(ws->written_pitch(third_harmonic_wave));

    auto detuned_master = clean;
    set_param(detuned_master, "tune", 35.0);
    CHECK_FALSE(ws->written_pitch(detuned_master));

    // Drum omits written_pitch because tone-pitch is independent of root and One Shot decays decouple note length.
    const auto* drum_provider = devices.find("kj.drum");
    REQUIRE(drum_provider != nullptr);
    CHECK(drum_provider->written_pitch == nullptr);
}

TEST_CASE("Wave Synth bass written on F#1 produces no false overtone clashes in fit_item", "[audio][sample-fit]") {
    const auto devices = make_application_devices();
    Session session(Project{"BassFit", 120'000, 1, {}}, devices);
    const auto run = [&](std::vector<Command> cmds) { return session.commit(session.snapshot().revision, cmds).created; };

    const TrackId bass_track{run({AddTrack{"Bass"}}).front()};
    const TrackId voice_track{run({AddTrack{"Voice"}}).front()};
    run({AssignInstrument{bass_track, "kj.wave-synth"}});

    // Rich sawtooth bass holding F#1 (MIDI 30) for 2 bars (7680 ticks).
    std::istringstream bass_batch(
        "KJ-EDIT 1\n"
        "sources.add \"BassLine\" 7680\n");
    session.commit(session.snapshot().revision, read_batch(bass_batch));
    const auto src_id = std::to_string(session.snapshot().project->sources.back().id.value);
    std::istringstream bass_notes(
        "KJ-EDIT 1\n"
        "sources.add-note " + src_id + " 0 7600 30 110\n"
        "clips.place-source " + src_id + " " + std::to_string(bass_track.value) + " \"BassLine\" 0\n");
    session.commit(session.snapshot().revision, read_batch(bass_notes));

    // Sample singing notes in F# minor that sit well over F#1 (F#3, A3, B3, C#4, D4, C#4, A3, F#3).
    // Note: D4 (62) is a semitone above C#4 (61) — if C#3 (overtone 3 of F#1) were misread as a bass note, D4 would clash!
    const auto melody_audio = sing_notes({54, 57, 59, 61, 62, 61, 57, 54}, 0.5);
    const auto content = AssetMedia::create(rate, 1, melody_audio);
    run({AdmitAudioAsset{"VoiceInFSharpMinor", content}});
    const auto asset_id = session.snapshot().project->assets.back().id;
    const AudioRegionId region_id{run({AddAudioRegion{voice_track, asset_id, {}, 0, content->metadata().frames}}).front()};

    const auto report = fit_item(*session.snapshot().project, {region_id}, devices);
    // Base notes must contain ONLY the written F#1 (30), with no overtone notes at F#2 (42) or C#3 (49).
    REQUIRE(!report.base.notes.empty());
    for (const auto& base_note : report.base.notes)
        CHECK(static_cast<int>(std::lround(base_note.pitch)) == 30);
    CHECK(report.notes.clashes.empty());
    CHECK(report.notes.answer == FitAnswer::fits);

    // Now tune Wave Synth osc2 a fifth up (+7 st = C#2): written_pitch becomes false, so the audio is heard instead!
    std::istringstream fifth_batch(
        "KJ-EDIT 1\n"
        "devices.set-parameter " + std::to_string(bass_track.value) + " \"osc2-on\" \"b:1\"\n"
        "devices.set-parameter " + std::to_string(bass_track.value) + " \"osc2-coarse\" \"i:7\"\n"
        "devices.set-parameter " + std::to_string(bass_track.value) + " \"osc2-level\" \"f:80\"\n");
    session.commit(session.snapshot().revision, read_batch(fifth_batch));
    const auto* ws = devices.find("kj.wave-synth");
    const auto bass_it = std::ranges::find(session.snapshot().project->tracks, bass_track, &Track::id);
    REQUIRE(bass_it != session.snapshot().project->tracks.end());
    CHECK_FALSE(ws->written_pitch(bass_it->instrument));

    // Soloing the +7 st oscillator (osc1 muted) proves fit_item hears C#2 (MIDI 37) rather than reading written F#1 (30).
    std::istringstream osc2_only(
        "KJ-EDIT 1\n"
        "devices.set-parameter " + std::to_string(bass_track.value) + " \"osc1-level\" \"f:0\"\n");
    session.commit(session.snapshot().revision, read_batch(osc2_only));
    const auto heard_report = fit_item(*session.snapshot().project, {region_id}, devices);
    REQUIRE(!heard_report.base.notes.empty());
    const bool hears_fifth = std::ranges::any_of(heard_report.base.notes,
        [](const FitNote& n) { return static_cast<int>(std::lround(n.pitch)) == 37; });
    CHECK(hears_fifth);
}

TEST_CASE("Drum loops with matching swing score better than loops with different swing, and crowding is measured",
          "[audio][sample-fit]") {
    const auto devices = make_application_devices();
    Session session(Project{"DrumsFit", 120'000, 1, {}}, devices);
    const auto run = [&](std::vector<Command> cmds) { return session.commit(session.snapshot().revision, cmds).created; };

    const TrackId base_drums{run({AddTrack{"BaseDrums"}}).front()};
    const TrackId top_track{run({AddTrack{"TopLoop"}}).front()};
    run({RemoveInstrument{base_drums}, RemoveInstrument{top_track}});

    // Base: 16th-note groove with 64% swing (kick + hats).
    const auto base_content = AssetMedia::create(rate, 1, make_kick_hat_base(64.0, true));
    const auto same_swing_content = AssetMedia::create(rate, 1, make_hat_loop(64.0, true));
    const auto straight_content = AssetMedia::create(rate, 1, make_hat_loop(50.0, true));
    run({AdmitAudioAsset{"BaseSwung64", base_content},
         AdmitAudioAsset{"HatSwung64", same_swing_content},
         AdmitAudioAsset{"HatStraight50", straight_content}});
    const auto base_asset = session.snapshot().project->assets[0].id;
    const auto same_asset = session.snapshot().project->assets[1].id;
    const auto straight_asset = session.snapshot().project->assets[2].id;

    run({AddAudioRegion{base_drums, base_asset, {}, 0, base_content->metadata().frames}});
    const AudioRegionId same_region{run({AddAudioRegion{top_track, same_asset, {}, 0, same_swing_content->metadata().frames}}).front()};
    const auto same_report = fit_item(*session.snapshot().project, {same_region, {base_drums}}, devices);

    // Pitch part remains not-assessable for backward compatibility; rhythm part carries the drum answer.
    CHECK(same_report.notes.answer == FitAnswer::not_assessable);
    CHECK(same_report.notes.gap == FitGap::sample_unpitched);
    REQUIRE(same_report.rhythm.has_value());
    CHECK(same_report.rhythm->answer != RhythmFitAnswer::not_assessable);
    CHECK(same_report.rhythm->subdivision == RhythmSubdivision::sixteenth);
    REQUIRE(same_report.rhythm->swing_difference.has_value());
    CHECK(*same_report.rhythm->swing_difference < 4.0);

    // Now test straight (50% swing) hats over the same 64% swung base.
    const TrackId straight_track{run({AddTrack{"StraightLoop"}}).front()};
    run({RemoveInstrument{straight_track}});
    const AudioRegionId straight_region{run({AddAudioRegion{straight_track, straight_asset, {}, 0, straight_content->metadata().frames}}).front()};
    const auto diff_report = fit_item(*session.snapshot().project, {straight_region, {base_drums}}, devices);

    CHECK(diff_report.notes.answer == FitAnswer::not_assessable);
    REQUIRE(diff_report.rhythm.has_value());
    CHECK(diff_report.rhythm->answer == RhythmFitAnswer::off_groove);
    REQUIRE(diff_report.rhythm->swing_difference.has_value());
    CHECK(*diff_report.rhythm->swing_difference > 8.0);
    CHECK(same_report.rhythm->score > diff_report.rhythm->score + 15.0);

    // JSON output includes "rhythm":{"kind":"rhythm",...} and keeps "answer":"not-assessable" in advice.
    std::ostringstream json;
    write_fit(json, *session.snapshot().project, same_report);
    CHECK(json.str().find("\"answer\":\"not-assessable\"") != std::string::npos);
    CHECK(json.str().find("\"rhythm\":{\"kind\":\"rhythm\"") != std::string::npos);

    // Frequency-range crowding: kick over kick crowds the low band far more than hats over kick.
    const auto kick_audio = make_kick_only();
    const auto hat_audio = make_hat_loop(50.0, false);
    const auto beat_at = [](double sec) { return sec * 2.0; }; // 120 BPM
    const auto kick_over_kick = compare_rhythm_fit({kick_audio, rate, 1, {0, kick_audio.size()}},
                                                   {kick_audio, rate, 1, {0, kick_audio.size()}}, beat_at);
    const auto hat_over_kick = compare_rhythm_fit({hat_audio, rate, 1, {0, hat_audio.size()}},
                                                  {kick_audio, rate, 1, {0, kick_audio.size()}}, beat_at);
    CHECK(kick_over_kick.crowding > hat_over_kick.crowding + 35.0);
    CHECK(kick_over_kick.crowded_band == RhythmBand::low);
    CHECK(kick_over_kick.answer == RhythmFitAnswer::crowded);
    CHECK(hat_over_kick.answer == RhythmFitAnswer::sits_well);
}

TEST_CASE("fit_candidates returns five candidates ordered without hiding others when one fails", "[audio][sample-fit]") {
    const auto devices = make_application_devices();
    Session session(Project{"BatchFit", 120'000, 1, {}}, devices);
    const auto run = [&](std::vector<Command> cmds) { return session.commit(session.snapshot().revision, cmds).created; };

    // Base: C major chords on Poly Synth (C, Am, F, G) for 4 bars.
    const TrackId keys{run({AddTrack{"Keys"}}).front()};
    run({AssignInstrument{keys, "kj.poly-synth"}});
    std::istringstream src_batch("KJ-EDIT 1\nsources.add \"Chords\" 15360\n");
    session.commit(session.snapshot().revision, read_batch(src_batch));
    const auto src = std::to_string(session.snapshot().project->sources.back().id.value);
    std::ostringstream notes_stream;
    notes_stream << "KJ-EDIT 1\n";
    int bar = 0;
    for (const auto& chord : {std::array{48, 60, 64, 67}, std::array{45, 57, 60, 64},
                              std::array{41, 57, 60, 65}, std::array{43, 59, 62, 67}}) {
        for (const int pitch : chord)
            notes_stream << "sources.add-note " << src << ' ' << bar * 3840 << " 3800 " << pitch << " 90\n";
        ++bar;
    }
    notes_stream << "clips.place-source " << src << ' ' << keys.value << " \"Chords\" 0\n";
    std::istringstream notes_in(notes_stream.str());
    session.commit(session.snapshot().revision, read_batch(notes_in));

    // Four real candidate assets + 1 missing asset ID = 5 candidates in one request.
    const std::vector<double> c_melody{67, 64, 72, 67, 69, 64, 60, 69, 65, 69, 72, 65, 67, 71, 74, 67};
    auto shifted_melody = [&](double st) {
        auto m = c_melody;
        for (auto& n : m) n += st;
        return sing_notes(m, 0.5);
    };
    const auto best_content = AssetMedia::create(rate, 1, shifted_melody(0));      // Fits as-is
    const auto shiftable_content = AssetMedia::create(rate, 1, shifted_melody(-2)); // Fits with +2 st shift
    const auto clashing_content = AssetMedia::create(rate, 1, sing_notes({61, 66, 61, 66, 61, 66, 61, 66}, 0.5)); // Chromatic clash
    const auto drum_content = AssetMedia::create(rate, 1, make_hat_loop(50.0, false)); // Unpitched rhythm candidate

    run({AdmitAudioAsset{"Clashing", clashing_content},
         AdmitAudioAsset{"Shiftable", shiftable_content},
         AdmitAudioAsset{"BestFit", best_content},
         AdmitAudioAsset{"Drums", drum_content}});
    const auto a_clash = session.snapshot().project->assets[0].id;
    const auto a_shift = session.snapshot().project->assets[1].id;
    const auto a_best = session.snapshot().project->assets[2].id;
    const auto a_drums = session.snapshot().project->assets[3].id;
    const AudioAssetId a_missing{9999};

    // Pass all 5 in mixed order with the missing asset in the middle.
    const FitCandidatesRequest req{Tick{0}, {a_clash, a_missing, a_shift, a_drums, a_best}, {}, 0};
    const auto report = fit_candidates(*session.snapshot().project, req, devices);

    REQUIRE(report.candidates.size() == 5);
    CHECK(report.mixed_kinds);
    // Pitched group comes first, ordered best -> shiftable -> clashing.
    CHECK(report.candidates[0].asset == a_best);
    CHECK(report.candidates[0].kind == FitCandidateKind::pitch);
    CHECK(report.candidates[0].rank == 1u);

    CHECK(report.candidates[1].asset == a_shift);
    CHECK(report.candidates[1].kind == FitCandidateKind::pitch);
    CHECK(report.candidates[1].rank == 2u);

    CHECK(report.candidates[2].asset == a_clash);
    CHECK(report.candidates[2].kind == FitCandidateKind::pitch);
    CHECK(report.candidates[2].rank == 3u);

    // Rhythmic candidate is ranked in its own kind (rank 1), not scored against pitched ones.
    CHECK(report.candidates[3].asset == a_drums);
    CHECK(report.candidates[3].kind == FitCandidateKind::rhythm);
    CHECK(report.candidates[3].rank == 1u);

    // Failing candidate carries its own error and does not hide the other four.
    CHECK(report.candidates[4].asset == a_missing);
    CHECK(report.candidates[4].kind == FitCandidateKind::error);
    CHECK_FALSE(report.candidates[4].rank.has_value());
    CHECK(report.candidates[4].error_code == "missing");
    CHECK_FALSE(report.candidates[4].error_message.empty());

    std::ostringstream json;
    write_fit_candidates(json, *session.snapshot().project, report);
    CHECK(json.str().find("\"algorithm\":\"sample-fit-candidates\"") != std::string::npos);
    CHECK(json.str().find("\"mixedKinds\":true") != std::string::npos);
    CHECK(json.str().find("\"kind\":\"error\"") != std::string::npos);

    // Validation & cancellation checks.
    CHECK_THROWS_AS(fit_candidates(*session.snapshot().project, {Tick{0}, {}, {}, 0}, devices), Error);
    std::vector<AudioAssetId> too_many(fit_max_candidates + 1, a_best);
    CHECK_THROWS_AS(fit_candidates(*session.snapshot().project, {Tick{0}, too_many, {}, 0}, devices), Error);

    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(fit_candidates(*session.snapshot().project, req, devices, nullptr, stop.get_token()), AudioCancelled);

    // AudioJobs::submit_fit_candidates runs asynchronously and publishes under "fitCandidates".
    AudioJobs jobs(devices);
    jobs.submit_fit_candidates("owner", "batch-fit", session.snapshot().project, {"session", 1, {}, {}}, req, nullptr);
    auto job = jobs.status("owner", "batch-fit", AudioJobKind::analysis);
    // Shared Debug CI runners can be heavily loaded while another test shard renders.
    for (const auto deadline = AudioJobs::Clock::now() + std::chrono::seconds(120);
         (job.state == AudioJobState::queued || job.state == AudioJobState::running) && AudioJobs::Clock::now() < deadline;
         job = jobs.status("owner", "batch-fit", AudioJobKind::analysis))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(job.state == AudioJobState::completed);
    CHECK(std::string(job.listening_key) == "fitCandidates");
    REQUIRE(job.listening != nullptr);
    CHECK(job.listening->find("\"algorithm\":\"sample-fit-candidates\"") != std::string::npos);
}
