#include "../test_devices.hpp"
#include <catch2/catch_test_macros.hpp>
#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <sstream>

using namespace kj;

TEST_CASE("Timing operations share atomic validation, stable identity and history", "[contract][unit]") {
    Session session(Project{"Timeline", 120'000, 1, {}});
    std::istringstream batch(
        "KJ-EDIT 1\ntempo.add-point 3840 140125\nmeter.add-point 3840 3 4\n"
        "meter.add-point 6720 6 8\ntempo.add-point 240 107003\n");
    const auto commands = read_batch(batch);
    const auto preview = session.preview(0, commands);
    REQUIRE(preview.created_timing == std::vector<std::uint64_t>{3, 4, 5, 6});
    CHECK(session.snapshot().project->tempos.size() == 1);
    const auto added = session.commit(0, commands);
    REQUIRE(*added.state.project == *preview.state.project);
    CHECK(added.state.project->tempos[1].id == TempoPointId{6});
    const auto reject = [&](Command command) {
        CHECK_THROWS_AS(session.commit(1, std::span{&command, 1}), Error);
        CHECK(session.snapshot().project == added.state.project);
    };
    reject(SetTempo{121'000});
    reject(MoveTempoPoint{{1}, {120}});
    reject(RemoveMeterPoint{{2}});
    reject(AddTempoPoint{{240}, 150'000});
    reject(AddMeterPoint{{4000}, {3, 4}});
    reject(EditMeterPoint{{4}, {5, 4}});
    reject(MoveMeterPoint{{4}, {7680}});
    reject(RemoveMeterPoint{{4}});
    reject(EditMeterPoint{{5}, {5, 7}});
    const Command changes[]{EditTempoPoint{{1}, 125'000}, MoveTempoPoint{{3}, {4200}},
        RemoveTempoPoint{{6}}, EditMeterPoint{{5}, {12, 8}}, RemoveMeterPoint{{4}}, MoveMeterPoint{{5}, {7680}}};
    const auto edited = session.commit(1, changes);
    CHECK(edited.state.project->tempos[1] == TempoPoint{{3}, {4200}, 140'125});
    CHECK(edited.state.project->meters[1] == MeterPoint{{5}, {7680}, {12, 8}});
    CHECK(*session.undo(2).project == *added.state.project);
    CHECK(*session.redo(3).project == *edited.state.project);
    std::ostringstream saved;
    write_project(saved, *session.snapshot().project);
    std::istringstream reopened(saved.str());
    CHECK(read_project(reopened) == *edited.state.project);
    session.undo(4);
    const auto blank = session.undo(5);
    const Command after_undo[]{AddTempoPoint{{480}, 125'000}};
    CHECK(session.commit(blank.revision, after_undo).created_timing == std::vector<std::uint64_t>{7});
}

TEST_CASE("Meter boundaries, source subdivisions and position round trips are exact", "[unit]") {
    const MeterPoint points[]{{{2}, {}, {4, 4}}, {{3}, {3840}, {3, 4}}, {{4}, {6720}, {6, 8}},
                              {{5}, {12480}, {4, 4}}};
    const MeterIndex meter(points);
    const auto waltz = meter.position({4800});
    const auto compound = meter.position({7200});
    CHECK(waltz.bar == 2);
    CHECK(waltz.beat == 2);
    CHECK(waltz.meter.beat_ticks() == 960);
    CHECK(compound.bar == 3);
    CHECK(compound.beat == 2);
    CHECK(compound.meter.beat_ticks() == 480);
    CHECK(meter.position({12480}).bar == 5);
    CHECK(meter.previous_bar({6720}) == Tick{3840});
    CHECK(meter.next_bar({6720}) == Tick{9600});
    CHECK(meter.snap_bar({8160}) == Tick{9600});
    CHECK(meter.snap_bar({8159}) == Tick{6720});
    CHECK(meter.snap_bar({max_tick}) <= Tick{max_tick});
    for (const Tick tick : {Tick{}, Tick{3990}, Tick{7441}, Tick{12480}, Tick{max_tick}}) {
        const auto location = meter.position(tick);
        CHECK(meter.tick(location.bar, location.beat, location.beat_tick) == tick);
    }
    CHECK_THROWS_AS(meter.tick(2, 4, 0), Error);
    CHECK(snap_to(250, ticks_per_quarter / 4) == 240);
    CHECK(snap_to(250, ticks_per_quarter / 6) == 320);
    CHECK(snap_to(250, 0) == 250);
}

TEST_CASE("Format 3 rejects invalid and incomplete maps", "[persistence]") {
    for (const auto* content : {
        "end\n", "tempo 1 0 120000\nend\n", "meter 2 0 4 4\nend\n",
        "tempo 1 1 120000\nmeter 2 0 4 4\nend\n", "tempo 1 0 120000\nmeter 2 0 6 7\nend\n",
        "tempo 1 0 120000\ntempo 3 0 140000\nmeter 2 0 4 4\nend\n",
        "tempo 1 0 120000\nmeter 2 0 4 4\nmeter 3 3600 3 4\nend\n",
        "tempo 1 0 120000\nmeter 1 0 4 4\nend\n", "tempo 1 0 120000\nmeter 2 0 6\n",
        "tempo 1 0 120000\nmeter 2 0 6 8\n"
    }) {
        CAPTURE(content);
        std::istringstream input(std::string("KJ-PROJECT 3\nproject \"x\" 1 1 4\n") + content);
        CHECK_THROWS_AS(read_project(input), Error);
    }
}

TEST_CASE("Playback and reference excerpts align across a tempo boundary", "[audio]") {
    Project project{"Crossing", 120'000, 6, {{{1}, "Piano", {
        {{2}, "One", {}, {1920}, {1}}, {{3}, "Two", {1920}, {1920}, {1}}
    }}}, {{{1}, "Linked", {1920}, {{{4}, {{480}, {960}, 69, 100}},
                                  {{5}, {{960}, {480}, 72, 81}}}}}, 2};
    project.tempos.push_back({{3}, {960}, 60'000});
    project.next_timing_id = 4;
    const auto live = prepare_playback(project, 48'000, kj::test::devices());
    REQUIRE(live.voices.size() == 4);
    CHECK(live.voices[0].begin == 12'000);
    CHECK(live.voices[0].end == 48'000);
    CHECK(live.voices[1].begin == 24'000);
    CHECK(live.voices[2].begin == 96'000);
    CHECK(playback_tick(live, 24'000) == Tick{960});
    CHECK(playback_tick(live, 36'000) == Tick{1200});
    CHECK(playback_tick(live, live.frames) == Tick{3840});
    const auto full = render_signal(project, {}, kj::test::devices());
    REQUIRE(full.audio.mono.size() == live.frames);
    const auto excerpt = render_signal(project, {48'000, TickRange{{720}, {1200}}}, kj::test::devices());
    CHECK(excerpt.start_frame == 18'000);
    REQUIRE(excerpt.audio.mono.size() == 18'000);
    CHECK(std::ranges::equal(excerpt.audio.mono, std::span(full.audio.mono).subspan(18'000, 18'000)));
    project.meters.push_back({{4}, {3840}, {6, 8}});
    project.next_timing_id = 5;
    CHECK(render_reference(project, kj::test::devices()).mono == full.audio.mono);
}

TEST_CASE("Sample inverse selects the greatest tick at a shared quantized frame", "[unit]") {
    const TempoPoint points[]{{{1}, {}, 999'000}, {{3}, {1}, 888'000}, {{4}, {2}, 999'000}};
    const TempoIndex timing(points, 8000);
    CHECK(timing.frame({1}) == SampleFrame{0});
    CHECK(timing.tick({0}) == Tick{1});
    CHECK(timing.tick({std::numeric_limits<std::uint64_t>::max()}) == Tick{max_tick});
    CHECK_THROWS_AS(TempoIndex(points, 192'001), Error);
}

TEST_CASE("Tempo ramp command supports discovery, preview, undo, redo and format 17 persistence", "[contract][persistence][unit]") {
    std::ostringstream discovery;
    write_discovery(discovery, kj::test::devices(), Discovery::routing);
    const auto published = discovery.str();
    const auto at = published.find("\"name\":\"tempo.set-ramp\"");
    REQUIRE(at != std::string::npos);
    const auto field = published.find("\"name\":\"ramp\"", at);
    REQUIRE(field != std::string::npos);
    CHECK(published.substr(field, published.find('}', field) - field).find("\"minimum\":0,\"maximum\":1,\"default\":0") !=
          std::string::npos);

    Session session(Project{"RampAPI", 60'000, 1, {}});
    std::istringstream batch("KJ-EDIT 1\ntempo.add-point 960 120000\ntempo.set-ramp 1 1\n");
    const auto commands = read_batch(batch);
    const auto preview = session.preview(0, commands);
    REQUIRE(preview.state.project->tempos.size() == 2);
    CHECK(preview.state.project->tempos[0].ramp);
    CHECK_FALSE(preview.state.project->tempos[1].ramp);
    CHECK_FALSE(session.snapshot().project->tempos[0].ramp);

    const auto committed = session.commit(0, commands);
    REQUIRE(*committed.state.project == *preview.state.project);
    CHECK_FALSE(session.undo(1).project->tempos[0].ramp);
    CHECK(session.redo(2).project->tempos[0].ramp);

    std::ostringstream saved;
    write_project(saved, *session.snapshot().project);
    const auto text = saved.str();
    CHECK(text.starts_with("KJ-PROJECT 27\n"));
    CHECK(text.find("tempo 1 0 60000 1\n") != std::string::npos);
    CHECK(text.find("tempo 3 960 120000\n") != std::string::npos);
    std::istringstream reopened(text);
    unsigned format = 0;
    const auto loaded = read_project(reopened, &format);
    CHECK(format == project_format_version);
    CHECK(loaded == *committed.state.project);

    // Format 16 rejects a 4th field on tempo; format 17 rejects values other than 0 or 1.
    std::istringstream bad_v16("KJ-PROJECT 16\nproject \"x\" 1 1 3 0\nassets 1 1 0\ntempo 1 0 120000 1\nmeter 2 0 4 4\nend\n");
    CHECK_THROWS_AS(read_project(bad_v16), Error);
    std::istringstream bad_v17("KJ-PROJECT 17\nproject \"x\" 1 1 3 0\nassets 1 1 0\ntempo 1 0 120000 2\nmeter 2 0 4 4\nend\n");
    CHECK_THROWS_AS(read_project(bad_v17), Error);
    std::istringstream explicit_zero("KJ-PROJECT 17\nproject \"x\" 1 1 3 0\nassets 1 1 0\ntempo 1 0 120000 0\nmeter 2 0 4 4\nend\n");
    CHECK_FALSE(read_project(explicit_zero).tempos[0].ramp);
}

TEST_CASE("Linear tempo ramps integrate in closed form and align live and offline renders", "[audio][unit]") {
    // 60 -> 120 BPM over 1 quarter note (960 ticks): exact duration is ln(2) seconds.
    const TempoPoint accel[]{{{1}, {0}, 60'000, true}, {{3}, {960}, 120'000, false}};
    const TempoIndex timing(accel, 48'000);
    const auto expected_frames = static_cast<std::uint64_t>(std::floor(48'000.0 * std::numbers::ln2));
    CHECK(timing.frame({0}) == SampleFrame{0});
    CHECK(timing.frame({960}) == SampleFrame{expected_frames});
    CHECK(timing.frame({1920}) == SampleFrame{static_cast<std::uint64_t>(std::floor(48'000.0 * (std::numbers::ln2 + 0.5)))});
    CHECK(timing.tempo_at({0}) == 60'000);
    CHECK(timing.tempo_at({480}) == 90'000);
    CHECK(timing.tempo_at({960}) == 120'000);
    CHECK(tempo_at(accel, {480}) == 90'000);

    const auto elapsed = TempoIndex::milliseconds(accel);
    CHECK(elapsed.frame({960}) == SampleFrame{static_cast<std::uint64_t>(std::floor(1000.0 * std::numbers::ln2))});

    // Ritardando 120 -> 60 BPM over 960 ticks has the exact same integral ln(2) seconds.
    const TempoPoint ritard[]{{{1}, {0}, 120'000, true}, {{3}, {960}, 60'000, false}};
    CHECK(TempoIndex(ritard, 48'000).frame({960}) == SampleFrame{expected_frames});

    // Shallow 1-milli-BPM ramp exercises the small-r Taylor branch cleanly.
    const TempoPoint shallow[]{{{1}, {0}, 120'000, true}, {{3}, {960}, 120'001, false}};
    CHECK(TempoIndex(shallow, 48'000).frame({960}) == SampleFrame{23'999});

    // Live playback and offline renders (mono and production stereo) share identical positions across ramps.
    Project project{"RampSync", 60'000, 6, {{{1}, "Piano", {
        {{2}, "One", {}, {1920}, {1}}
    }}}, {{{1}, "Phrase", {1920}, {{{4}, {{0}, {960}, 69, 100}}, {{5}, {{960}, {960}, 72, 90}}}}}, 2};
    project.tempos = {{{1}, {0}, 60'000, true}, {{3}, {960}, 120'000, true}, {{4}, {1920}, 90'000, false}};
    project.next_timing_id = 5;

    const auto live = prepare_playback(project, 48'000, kj::test::devices());
    REQUIRE(live.voices.size() == 2);
    CHECK(live.voices[0].begin == 0);
    CHECK(live.voices[0].end == expected_frames);
    CHECK(live.voices[1].begin == expected_frames);
    CHECK(live.voices[1].end == live.timing.frame({1920}).value);
    CHECK(playback_tick(live, expected_frames) == Tick{960});
    CHECK(playback_tick(live, live.frames) == Tick{1920});

    const auto mono_full = render_signal(project, {}, kj::test::devices());
    REQUIRE(mono_full.audio.mono.size() == live.frames);
    const auto mono_excerpt = render_signal(project, {48'000, TickRange{{480}, {1440}}}, kj::test::devices());
    CHECK(mono_excerpt.start_frame == live.timing.frame({480}).value);
    REQUIRE(mono_excerpt.audio.mono.size() == live.timing.frame({1440}).value - live.timing.frame({480}).value);
    CHECK(std::ranges::equal(mono_excerpt.audio.mono,
                             std::span(mono_full.audio.mono).subspan(mono_excerpt.start_frame, mono_excerpt.audio.mono.size())));

    const auto stereo_full = render_signal(project, {48'000, {}, true}, kj::test::devices());
    CHECK(stereo_full.audio.frame_count() == live.frames);
}

TEST_CASE("Tempo ramp maps are monotonic, invertible and match stepped maps when unflagged", "[unit]") {
    const auto verify_properties = [](std::span<const TempoPoint> points, unsigned rate, bool ms) {
        const auto timing = ms ? TempoIndex::milliseconds(points) : TempoIndex(points, rate);
        std::vector<std::int64_t> ticks{0, 1, 2, max_tick - 1, max_tick};
        for (const auto& p : points) {
            for (std::int64_t delta : {-2, -1, 0, 1, 2}) {
                const auto candidate = std::clamp(p.start.value + delta, std::int64_t{0}, max_tick);
                ticks.push_back(candidate);
            }
        }
        for (std::size_t i = 0; i + 1 < points.size(); ++i) {
            const auto span = points[i + 1].start.value - points[i].start.value;
            for (int k = 1; k < 8; ++k) ticks.push_back(points[i].start.value + (span * k) / 8);
        }
        std::ranges::sort(ticks);
        ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());

        SampleFrame prev_frame{};
        for (const auto t : ticks) {
            const auto f = timing.frame({t});
            CHECK(f >= prev_frame);
            prev_frame = f;
            const auto bpm = timing.tempo_at({t});
            CHECK(bpm >= min_tempo);
            CHECK(bpm <= max_tempo);
            CHECK(bpm == tempo_at(points, {t}));

            // Exact invertibility: frame(tick(F)) <= F < frame(tick(F) + 1), and round-trip within 0 frames.
            for (const auto query : {f.value, f.value > 0 ? f.value - 1 : 0}) {
                const auto inv = timing.tick({query});
                CHECK(inv.value >= 0);
                CHECK(inv.value <= max_tick);
                CHECK(timing.frame(inv).value <= query);
                CHECK((inv.value == max_tick || timing.frame({inv.value + 1}).value > query));
            }
            const auto round_trip = timing.frame(timing.tick(f));
            CHECK(round_trip == f);
        }
        // Segment endpoints agree exactly with tempo_at.
        for (const auto& p : points) CHECK(timing.tempo_at(p.start) == p.milli_bpm);
    };

    // Stepped equivalence: ramp=false, equal adjacent BPMs with ramp=true, and ramp=true on last point.
    const std::vector<TempoPoint> stepped{{{1}, {0}, 108'000, false}, {{3}, {7680}, 132'000, false},
                                          {{4}, {15360}, 132'000, false}, {{5}, {26880}, 108'000, false}};
    const std::vector<TempoPoint> degenerate_ramps{{{1}, {0}, 108'000, false}, {{3}, {7680}, 132'000, true},
                                                   {{4}, {15360}, 132'000, false}, {{5}, {26880}, 108'000, true}};
    const TempoIndex a(stepped, 48'000), b(degenerate_ramps, 48'000);
    for (const std::int64_t t : {std::int64_t{0}, std::int64_t{1}, std::int64_t{7679}, std::int64_t{7680},
                                 std::int64_t{10000}, std::int64_t{15360}, std::int64_t{26880}, std::int64_t{50000},
                                 max_tick}) {
        CHECK(a.frame({t}) == b.frame({t}));
        CHECK(a.tick(a.frame({t})) == b.tick(b.frame({t})));
    }

    // Randomized mixed stepped + ramped maps across supported rates and extremes.
    std::mt19937_64 rng(0x71E2002ULL);
    std::uniform_int_distribution<unsigned> bpm_dist(min_tempo, max_tempo);
    std::uniform_int_distribution<int> coin(0, 1);
    for (const unsigned rate : {8000u, 44100u, 48000u, 192000u}) {
        std::vector<TempoPoint> map{{{1}, {0}, 10'000, true}, {{2}, {1}, 999'000, true},
                                    {{3}, {960}, 120'000, false}, {{4}, {1920}, 120'001, true},
                                    {{5}, {100'000}, 60'000, true}, {{6}, {max_tick}, 240'000, true}};
        verify_properties(map, rate, false);

        std::vector<std::int64_t> starts{0};
        std::uniform_int_distribution<std::int64_t> tick_dist(1, max_tick - 1);
        for (int i = 0; i < 16; ++i) starts.push_back(tick_dist(rng));
        std::ranges::sort(starts);
        starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
        std::vector<TempoPoint> random_map;
        for (std::size_t i = 0; i < starts.size(); ++i)
            random_map.push_back({{i + 1}, {starts[i]}, bpm_dist(rng), coin(rng) == 1});
        verify_properties(random_map, rate, false);
        verify_properties(random_map, 1000, true);
    }
}
