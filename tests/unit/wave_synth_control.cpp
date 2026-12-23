#include <wave_synth/control.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace {
using namespace kj::native::wave_synth_detail;

TEST_CASE("Wave Synth Envelope closed-form exponential segments and time-split invariance", "[unit][wave-synth]") {
    constexpr unsigned rate = 48000;

    // 0 ms segments last exactly 16 frames (minimum segment length).
    {
        EnvPatch p{0.0f, 0.0f, 0.5f, 0.0f};
        CHECK(Envelope::segment_frames(0.0f, rate) == 16u);
        Envelope env;
        env.trigger(false, false);
        CHECK(env.evaluate(p, rate) == 0.0f);
        CHECK(env.advance(8, p, rate) > 0.5f); // concave exponential attack rises above 0.5 at midpoint
        CHECK(env.stage == Envelope::Stage::attack);
        CHECK(env.advance(8, p, rate) == Catch::Approx(1.0f));
        CHECK(env.stage == Envelope::Stage::decay);
        // Decay midpoint is convex (below linear midpoint 0.75)
        CHECK(env.advance(8, p, rate) < 0.75f);
        CHECK(env.advance(8, p, rate) == Catch::Approx(0.5f));
        CHECK(env.stage == Envelope::Stage::sustain);
        // Release starts from current value (0.5) and ends at exact 0.0f after 16 frames
        env.release(p, rate);
        CHECK(env.evaluate(p, rate) == Catch::Approx(0.5f));
        CHECK(env.advance(8, p, rate) < 0.25f);
        CHECK(env.advance(8, p, rate) == 0.0f);
        CHECK(env.is_done());
    }

    // Release from mid-attack starts from exact current value.
    {
        EnvPatch p{100.0f, 200.0f, 0.7f, 50.0f};
        Envelope env;
        env.trigger(false, false);
        const float mid = env.advance(1200, p, rate); // 25 ms into 100 ms attack
        REQUIRE(mid > 0.1f);
        REQUIRE(mid < 0.99f);
        env.release(p, rate);
        CHECK(env.evaluate(p, rate) == mid);
        const float rel_mid = env.advance(1200, p, rate);
        CHECK(rel_mid > 0.0f);
        CHECK(rel_mid < mid * 0.5f);
        CHECK(env.advance(1200, p, rate) == 0.0f);
        CHECK(env.is_done());
    }

    // Sustain == 0 with end_on_zero_sustain ends immediately after decay.
    {
        EnvPatch p{10.0f, 20.0f, 0.0f, 200.0f};
        Envelope env;
        env.trigger(false, true);
        env.advance(Envelope::segment_frames(10.0f, rate) + Envelope::segment_frames(20.0f, rate), p, rate);
        CHECK(env.is_done());
        CHECK(env.evaluate(p, rate) == 0.0f);
    }

    // Mono retrigger restarts attack from current value (no zero drop).
    {
        EnvPatch p{50.0f, 100.0f, 0.6f, 200.0f};
        Envelope env;
        env.trigger(false, true);
        const float before = env.advance(1200, p, rate);
        REQUIRE(before > 0.2f);
        env.trigger(true, true);
        CHECK(env.evaluate(p, rate) == before);
        CHECK(env.stage == Envelope::Stage::attack);
        CHECK(env.advance(600, p, rate) > before);
    }

    // Time-division invariance: bit-identical across chunk sizes 1, 7, 16, 64, 256, and full step.
    {
        EnvPatch p{12.5f, 45.0f, 0.42f, 30.0f};
        constexpr std::uint64_t hold_frames = 3500;
        constexpr std::uint64_t rel_frames = 1800;

        auto run_chunked = [&](const std::vector<std::uint64_t>& chunks) {
            Envelope e;
            e.trigger(false, true);
            std::vector<float> out;
            out.reserve(hold_frames + rel_frames);
            std::uint64_t pos = 0;
            bool released = false;
            std::size_t ci = 0;
            while (pos < hold_frames + rel_frames) {
                std::uint64_t step = chunks[ci++ % chunks.size()];
                if (!released && pos + step > hold_frames) step = hold_frames - pos;
                if (pos + step > hold_frames + rel_frames) step = hold_frames + rel_frames - pos;
                e.advance(step, p, rate);
                pos += step;
                if (!released && pos == hold_frames) {
                    e.release(p, rate);
                    released = true;
                }
            }
            return e;
        };

        const Envelope ref = run_chunked({hold_frames + rel_frames});
        for (const auto& split : {std::vector<std::uint64_t>{1},
                                  std::vector<std::uint64_t>{7},
                                  std::vector<std::uint64_t>{16},
                                  std::vector<std::uint64_t>{64},
                                  std::vector<std::uint64_t>{256},
                                  std::vector<std::uint64_t>{3, 19, 5, 113, 1, 31}}) {
            const Envelope got = run_chunked(split);
            CHECK(got.stage == ref.stage);
            CHECK(got.stage_frame == ref.stage_frame);
            CHECK(got.current_value == ref.current_value);
        }
    }
}

TEST_CASE("Wave Synth LFO shapes, sync divisions, per-note fade and shared seek phase", "[unit][wave-synth]") {
    constexpr unsigned rate = 48000;
    constexpr unsigned bpm_120 = 120000;

    // All six shapes at key phase points.
    CHECK(lfo_shape_value(LfoWave::sine, 0.0, 1) == Catch::Approx(0.0f).margin(1e-6f));
    CHECK(lfo_shape_value(LfoWave::sine, 0.25, 1) == Catch::Approx(1.0f));
    CHECK(lfo_shape_value(LfoWave::sine, 0.75, 1) == Catch::Approx(-1.0f));

    CHECK(lfo_shape_value(LfoWave::triangle, 0.0, 1) == Catch::Approx(0.0f));
    CHECK(lfo_shape_value(LfoWave::triangle, 0.25, 1) == Catch::Approx(1.0f));
    CHECK(lfo_shape_value(LfoWave::triangle, 0.5, 1) == Catch::Approx(0.0f));
    CHECK(lfo_shape_value(LfoWave::triangle, 0.75, 1) == Catch::Approx(-1.0f));

    CHECK(lfo_shape_value(LfoWave::ramp_up, 0.0, 1) == Catch::Approx(-1.0f));
    CHECK(lfo_shape_value(LfoWave::ramp_up, 0.5, 1) == Catch::Approx(0.0f));
    CHECK(lfo_shape_value(LfoWave::ramp_down, 0.0, 1) == Catch::Approx(1.0f));
    CHECK(lfo_shape_value(LfoWave::ramp_down, 0.5, 1) == Catch::Approx(0.0f));

    CHECK(lfo_shape_value(LfoWave::square, 0.1, 1) == 1.0f);
    CHECK(lfo_shape_value(LfoWave::square, 0.6, 1) == -1.0f);

    // Random holds constant within one cycle and changes on the next cycle.
    const float r0a = lfo_shape_value(LfoWave::random, 0.1, 42);
    const float r0b = lfo_shape_value(LfoWave::random, 0.9, 42);
    const float r1 = lfo_shape_value(LfoWave::random, 1.1, 42);
    CHECK(r0a == r0b);
    CHECK(r0a >= -1.0f);
    CHECK(r0a < 1.0f);
    CHECK(r1 != r0a);

    // Tempo divisions are strictly decreasing in duration from 4 bars (15360) to 1/32T (80).
    for (std::size_t i = 1; i < lfo_division_ticks.size(); ++i)
        CHECK(lfo_division_ticks[i] < lfo_division_ticks[i - 1]);

    // At 120 BPM (2 beats/sec), 1/4 note = 2 Hz, 1 bar = 0.5 Hz, 1/8 = 4 Hz.
    LfoPatch sync_p{LfoWave::sine, true, 2.0f, LfoDivision::quarter, LfoScope::shared, 0.0f, 0.0f};
    CHECK(lfo_frequency_hz(sync_p, bpm_120) == Catch::Approx(2.0));
    sync_p.division = LfoDivision::bar_1;
    CHECK(lfo_frequency_hz(sync_p, bpm_120) == Catch::Approx(0.5));
    sync_p.division = LfoDivision::eighth;
    CHECK(lfo_frequency_hz(sync_p, bpm_120) == Catch::Approx(4.0));
    // Rate modulation +/- 4 octaves
    CHECK(lfo_frequency_hz(sync_p, bpm_120, 2.0f) == Catch::Approx(16.0));
    CHECK(lfo_frequency_hz(sync_p, bpm_120, -1.0f) == Catch::Approx(2.0));

    // Per-note LFO with fade-in: starts at 0, reaches half at half fade, full after fade.
    {
        LfoPatch p{LfoWave::square, false, 1.0f, LfoDivision::quarter, LfoScope::per_note, 0.0f, 100.0f};
        Lfo lfo;
        lfo.reset_per_note(1000, 60, 0);
        CHECK(lfo.value(p, rate) == 0.0f);
        lfo.advance(2400, p, rate, bpm_120); // 50 ms
        CHECK(lfo.value(p, rate) == Catch::Approx(0.5f));
        lfo.advance(2400, p, rate, bpm_120); // 100 ms
        CHECK(lfo.value(p, rate) == Catch::Approx(1.0f));
    }

    // Shared LFO ignores fade and lands on the exact same phase after a seek (free and synced).
    {
        LfoPatch free_p{LfoWave::sine, false, 2.5f, LfoDivision::quarter, LfoScope::shared, 0.25f, 500.0f};
        Lfo running;
        running.reset_shared(0);
        running.advance(24000, free_p, rate, bpm_120);
        const float stateless = Lfo::evaluate_shared_stateless(24000, 960, free_p, rate, 0);
        CHECK(running.value(free_p, rate) == Catch::Approx(stateless).margin(1e-5f));

        LfoPatch synced_p{LfoWave::random, true, 2.0f, LfoDivision::quarter, LfoScope::shared, 0.0f, 500.0f};
        Lfo seeked;
        seeked.reset_shared(1);
        seeked.anchor_shared(72000, 2880, synced_p, rate); // 3 beats = cycle 3
        CHECK(seeked.value(synced_p, rate) == Lfo::evaluate_shared_stateless(72000, 2880, synced_p, rate, 1));
    }
}

TEST_CASE("Wave Synth SeededRandom depends on absolute start frame and pitch only", "[unit][wave-synth]") {
    auto a = SeededRandom::for_note(123456, 60);
    auto b = SeededRandom::for_note(123456, 60);
    auto diff_frame = SeededRandom::for_note(123457, 60);
    auto diff_pitch = SeededRandom::for_note(123456, 61);

    for (int i = 0; i < 16; ++i) {
        const auto va = a.next_u64();
        CHECK(va == b.next_u64());
        CHECK(va != diff_frame.next_u64());
        CHECK(va != diff_pitch.next_u64());
    }

    double sum = 0.0;
    auto dist = SeededRandom::for_note(0, 64);
    for (int i = 0; i < 10000; ++i) {
        const float x = dist.next_bipolar();
        REQUIRE(x >= -1.0f);
        REQUIRE(x < 1.0f);
        sum += static_cast<double>(x);
    }
    CHECK(std::abs(sum / 10000.0) < 0.03);
}

TEST_CASE("Wave Synth VoiceAllocator enforces every section 8 rule", "[unit][wave-synth]") {
    VoiceAllocator alloc;
    alloc.configure(PlayMode::poly, 4);

    // 1. Lowest free slot
    auto a0 = alloc.note_on(60, 100, 1);
    REQUIRE(a0.size() == 1u);
    CHECK(a0[0].kind == VoiceActionKind::start);
    CHECK(a0[0].slot == 0u);

    auto a1 = alloc.note_on(64, 100, 2);
    CHECK(a1[0].slot == 1u);
    auto a2 = alloc.note_on(67, 100, 3);
    CHECK(a2[0].slot == 2u);
    alloc.finish_slot(1);
    auto a3 = alloc.note_on(72, 100, 4);
    CHECK(a3[0].slot == 1u); // lowest free slot reused!

    // 2. Same pitch twice, paired by occurrence token
    alloc.reset();
    alloc.configure(PlayMode::poly, 4);
    auto dup1 = alloc.note_on(60, 100, 10);
    auto dup2 = alloc.note_on(60, 90, 20);
    CHECK(dup1[0].slot == 0u);
    CHECK(dup2[0].slot == 1u);
    auto rel1 = alloc.note_off(60, 10);
    REQUIRE(rel1.size() == 1u);
    CHECK(rel1[0].kind == VoiceActionKind::release);
    CHECK(rel1[0].slot == 0u);
    CHECK(alloc.slot(1).state == VoiceAllocator::SlotState::held);

    // 3. Note-off without a voice is ignored
    auto ghost = alloc.note_off(60, 999);
    CHECK(ghost.empty());

    // 4. Voice stealing priority: quietest released first, then oldest held; 64-frame spare fade
    alloc.reset();
    alloc.configure(PlayMode::poly, 3);
    alloc.note_on(60, 100, 1); // slot 0 (oldest held)
    alloc.note_on(62, 100, 2); // slot 1 (will be released, loud)
    alloc.note_on(64, 100, 3); // slot 2 (will be released, quietest)
    alloc.note_off(62, 2);
    alloc.note_off(64, 3);
    alloc.set_amplitude(1, 0.7f);
    alloc.set_amplitude(2, 0.2f);
    auto steal_rel = alloc.note_on(67, 100, 4);
    REQUIRE(steal_rel.size() == 2u);
    CHECK(steal_rel[0].kind == VoiceActionKind::fade);
    CHECK(steal_rel[0].slot == 2u); // quietest released stolen first
    CHECK(steal_rel[1].kind == VoiceActionKind::start);
    CHECK(alloc.active_count() == 3u);
    CHECK(alloc.fading_count() == 1u);

    // Now steal the remaining released slot (1)
    auto steal_rel2 = alloc.note_on(69, 100, 5);
    REQUIRE(steal_rel2.size() == 2u);
    CHECK(steal_rel2[0].kind == VoiceActionKind::fade);
    CHECK(steal_rel2[0].slot == 1u);

    // Now all 3 active voices are held; oldest held (slot 0) must be stolen
    auto steal_held = alloc.note_on(71, 100, 6);
    REQUIRE(steal_held.size() == 2u);
    CHECK(steal_held[0].kind == VoiceActionKind::fade);
    CHECK(steal_held[0].slot == 0u);

    // 5. All 8 spare slots full -> kills spare closest to silence
    alloc.reset();
    alloc.configure(PlayMode::poly, 2);
    alloc.note_on(60, 100, 1);
    alloc.note_on(62, 100, 2);
    std::uint32_t earliest_fader = total_voice_slots;
    for (std::uint64_t occ = 3; occ < 3 + spare_voice_slots; ++occ) {
        auto act = alloc.note_on(64, 100, occ);
        REQUIRE(act.size() == 2u);
        if (occ == 3) earliest_fader = act[0].slot;
        alloc.advance_fades(4); // earlier faders now have fewer remaining frames
    }
    REQUIRE(alloc.fading_count() == spare_voice_slots);
    auto overflow = alloc.note_on(72, 100, 100);
    REQUIRE(overflow.size() == 3u);
    CHECK(overflow[0].kind == VoiceActionKind::kill);
    CHECK(overflow[0].slot == earliest_fader); // closest to silence reused!
    CHECK(overflow[1].kind == VoiceActionKind::fade);
    CHECK(overflow[2].kind == VoiceActionKind::start);
    CHECK(alloc.fading_count() == spare_voice_slots);
    CHECK(alloc.occupied_count() <= total_voice_slots);

    // 6. Mono mode: last-note priority, return to held key, envelopes restart, glides on every note
    alloc.reset();
    alloc.configure(PlayMode::mono, 16);
    auto m1 = alloc.note_on(60, 100, 1);
    REQUIRE(m1.size() == 1u);
    CHECK(m1[0].kind == VoiceActionKind::start);
    CHECK_FALSE(m1[0].glide); // very first note after reset

    auto m2 = alloc.note_on(64, 100, 2);
    REQUIRE(m2.size() == 1u);
    CHECK(m2[0].kind == VoiceActionKind::retrigger_mono);
    CHECK(m2[0].slot == m1[0].slot);
    CHECK(m2[0].glide);

    auto m3 = alloc.note_on(67, 100, 3);
    CHECK(m3[0].kind == VoiceActionKind::retrigger_mono);

    // Releasing non-top key (64, occ=2) does nothing
    CHECK(alloc.note_off(64, 2).empty());
    // Releasing top key (67, occ=3) returns to 60 (occ=1)
    auto m_back = alloc.note_off(67, 3);
    REQUIRE(m_back.size() == 1u);
    CHECK(m_back[0].kind == VoiceActionKind::retrigger_mono);
    CHECK(m_back[0].pitch == 60u);
    CHECK(m_back[0].glide);
    // Releasing last key (60, occ=1) enters release
    auto m_rel = alloc.note_off(60, 1);
    REQUIRE(m_rel.size() == 1u);
    CHECK(m_rel[0].kind == VoiceActionKind::release);
    alloc.finish_slot(m1[0].slot);
    // Non-overlapping subsequent Mono note still glides from last pitch
    auto m4 = alloc.note_on(72, 100, 4);
    REQUIRE(m4.size() == 1u);
    CHECK(m4[0].kind == VoiceActionKind::start);
    CHECK(m4[0].glide);

    // 7. Legato mode: overlapping notes change_pitch with glide, non-overlapping notes start without glide
    alloc.reset();
    alloc.configure(PlayMode::legato, 16);
    auto l1 = alloc.note_on(60, 100, 1);
    CHECK(l1[0].kind == VoiceActionKind::start);
    CHECK_FALSE(l1[0].glide);
    auto l2 = alloc.note_on(65, 100, 2);
    REQUIRE(l2.size() == 1u);
    CHECK(l2[0].kind == VoiceActionKind::change_pitch);
    CHECK(l2[0].slot == l1[0].slot);
    CHECK(l2[0].glide);
    auto l_back = alloc.note_off(65, 2);
    REQUIRE(l_back.size() == 1u);
    CHECK(l_back[0].kind == VoiceActionKind::change_pitch);
    CHECK(l_back[0].pitch == 60u);
    CHECK(l_back[0].glide);
    auto l_rel = alloc.note_off(60, 1);
    CHECK(l_rel[0].kind == VoiceActionKind::release);
    // Non-overlapping note while previous is releasing fades the old voice and starts fresh without glide
    auto l3 = alloc.note_on(69, 100, 3);
    REQUIRE(l3.size() == 2u);
    CHECK(l3[0].kind == VoiceActionKind::fade);
    CHECK(l3[1].kind == VoiceActionKind::start);
    CHECK_FALSE(l3[1].glide);

    // 8. Lowering voices or changing mode fades excess voices over 64 frames
    alloc.reset();
    alloc.configure(PlayMode::poly, 16);
    for (std::uint64_t i = 1; i <= 10; ++i) alloc.note_on(48 + static_cast<unsigned>(i), 100, i);
    auto lowered = alloc.configure(PlayMode::poly, 4);
    CHECK(alloc.active_count() == 4u);
    CHECK(alloc.fading_count() == 6u);
    CHECK(lowered.size() == 6u);
    for (const auto& a : lowered) CHECK(a.kind == VoiceActionKind::fade);

    // Switching Poly -> Mono fades excess down to 1 active voice
    auto to_mono = alloc.configure(PlayMode::mono, 4);
    CHECK(alloc.active_count() == 1u);
    CHECK(alloc.occupied_count() <= total_voice_slots);
    CHECK_FALSE(to_mono.empty());
}

TEST_CASE("Wave Synth VoiceAllocator survives 10000 random events with no stuck note or overflow", "[unit][wave-synth]") {
    VoiceAllocator alloc;
    alloc.configure(PlayMode::poly, 16);

    std::mt19937 rng(0xC0FFEE12u);
    struct ActiveNote {
        unsigned pitch;
        std::uint64_t occurrence;
    };
    std::vector<ActiveNote> held_notes;
    std::uint64_t next_occ = 1;

    for (int step = 0; step < 10000; ++step) {
        const auto action = static_cast<unsigned>(rng() % 100u);
        if (action < 45u && held_notes.size() < 48u) {
            // Note-on (including intentional duplicate pitches)
            const auto pitch = static_cast<unsigned>(36u + (rng() % 48u));
            const auto vel = static_cast<unsigned>(1u + (rng() % 127u));
            const std::uint64_t occ = next_occ++;
            alloc.note_on(pitch, vel, occ);
            held_notes.push_back({pitch, occ});
        } else if (action < 85u && !held_notes.empty()) {
            // Note-off for a held note
            const std::size_t idx = rng() % held_notes.size();
            alloc.note_off(held_notes[idx].pitch, held_notes[idx].occurrence);
            held_notes.erase(held_notes.begin() + static_cast<std::ptrdiff_t>(idx));
        } else if (action < 90u) {
            // Unmatched note-off (should be ignored)
            alloc.note_off(60u, 999999999ull + static_cast<std::uint64_t>(step));
        } else if (action < 94u) {
            // Change mode or voice limit
            const PlayMode mode = static_cast<PlayMode>(rng() % 3u);
            const std::int32_t limit = 1 + static_cast<std::int32_t>(rng() % 32u);
            alloc.configure(mode, limit);
        } else {
            // Advance fades and finish some released voices
            alloc.advance_fades(16u);
            for (std::uint32_t s = 0; s < total_voice_slots; ++s) {
                if (alloc.slot(s).state == VoiceAllocator::SlotState::released && (rng() % 3u == 0u)) {
                    alloc.finish_slot(s);
                } else if (alloc.slot(s).state == VoiceAllocator::SlotState::released) {
                    alloc.set_amplitude(s, static_cast<float>(rng() % 100u) / 100.0f);
                }
            }
        }

        const std::uint32_t eff_limit =
            alloc.play_mode() == PlayMode::poly ? static_cast<std::uint32_t>(alloc.voice_limit()) : 1u;
        REQUIRE(alloc.active_count() <= eff_limit);
        REQUIRE(alloc.active_count() <= max_active_voices);
        REQUIRE(alloc.fading_count() <= spare_voice_slots);
        REQUIRE(alloc.occupied_count() <= total_voice_slots);
    }

    // Release every still-held note, finish all releases and fades -> 0 stuck notes!
    for (const auto& n : held_notes) alloc.note_off(n.pitch, n.occurrence);
    alloc.advance_fades(steal_fade_frames);
    for (std::uint32_t s = 0; s < total_voice_slots; ++s) {
        if (alloc.slot(s).state == VoiceAllocator::SlotState::released) alloc.finish_slot(s);
    }
    CHECK(alloc.active_count() == 0u);
    CHECK(alloc.fading_count() == 0u);
    CHECK(alloc.occupied_count() == 0u);
}

} // namespace
