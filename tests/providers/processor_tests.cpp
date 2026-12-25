#include "test_provider.hpp"
#include "affine.hpp"
#include <kj/audio_jobs.hpp>
#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <catch2/catch_test_macros.hpp>
#include <sstream>
#include <thread>
#include <cmath>

using namespace kj;

TEST_CASE("Stateful track aligns stereo and reconstructs excerpts", "[architecture][audio][contract]") {
    const DeviceCatalog catalog{{&test::memory_fixture()}, "test.memory"};
    Project source{"Memory", 120'000, 6, {{{1}, "Track", {{{2}, "Clip", {}, {960}, {1}}}}},
        {{{1}, "Notes", {960}, {{{3}, {{1}, {479}, 69, 100}}, {{4}, {{2}, {958}, 69, 64}},
                                {{5}, {{480}, {100}, 71, 72}}}}}, 2};
    Session session(source, catalog);
    std::istringstream edit("KJ-EDIT 1\ndevices.assign-instrument 1 \"test.memory\"\n"
                            "devices.set-parameter 1 \"level\" \"f:0.2\"\ntempo.add-point 480 60000\n");
    const auto commands = read_batch(edit);
    auto candidate = session.preview(0, commands).state.project;
    REQUIRE(*session.snapshot().project == source);
    const auto project = session.commit(0, commands).state.project;
    REQUIRE(*project == *candidate);
    std::stringstream wire;
    write_project(wire, *project);
    const auto reopened = read_project(wire);
    REQUIRE(reopened == *project);
    CHECK_THROWS_AS(render_production_signal(reopened, {}, empty_device_catalog), Error);
    const auto before = test::released.load();
    {
        const auto live = prepare_playback(reopened, 48000, catalog);
        REQUIRE(live.processors.size() == 1);
        const auto& lane = live.processors.front();
        CHECK(lane.lane->instance->capture() == reopened.tracks.front().instrument);
        REQUIRE(lane.events.size() == 6);
        CHECK(lane.events[1].message.velocity == 64);
        CHECK(lane.events[0].message.occurrence != lane.events[1].message.occurrence);
        CHECK_FALSE(lane.events[2].message.on);
        CHECK(lane.events[3].message.on);
        CHECK(lane.events[2].frame == lane.events[3].frame);
        CHECK(live.boundaries.back().tempo == 60000);
        const auto mix = prepare_mix(reopened, live, true);
        const auto audio = render_production_signal(*candidate, {}, catalog).audio;
        REQUIRE(audio.frame_count() == 36008);
        CHECK(audio.stereo[48] == 0);
        CHECK(audio.stereo[50] == 6553);
        CHECK(audio.stereo[51] == -3277);
        CHECK(audio.stereo[100] == 13107);
        CHECK(audio.stereo[72000] > 0);
        const auto range = render_production_signal(reopened, {48000, TickRange{{481}, {960}}}, catalog);
        CHECK(std::ranges::equal(range.audio.stereo, std::span(audio.stereo).subspan(24100, 47900)));
        bool parity = true;
        std::jthread callback([&] {
            MixScratch work;
            std::array<float, 97> l{}, r{};
            for (std::size_t i = 0; i < live.frames; i += l.size()) {
                mix_stereo(live, mix, i, l, r, work);
                for (std::size_t j = 0; j < l.size() && i + j < live.frames; ++j)
                    parity &= std::lround(l[j] * 32767) == audio.stereo[2 * (i + j)] && r[j] == -l[j] / 2;
            }
            mix_stereo(live, mix, 500, l, r, work);
            parity &= l.front() == 0;
            mix_stereo(live, mix, 0, l, r, work);
            parity &= l[25] > 0;
        });
        callback.join();
        CHECK(parity);
    }
    CHECK(test::released.load() == before + 3);
    CHECK(test::destroyed.load() == test::released.load());
    CHECK(test::callback_destructions.load() == 0);
    test::tail = -1;
    CHECK_THROWS_AS(prepare_playback(reopened, 48000, catalog), Error);
    test::tail = 8;
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(prepare_playback(reopened, 48000, catalog, stop.get_token()), AudioCancelled);
}

TEST_CASE("Linked pattern lanes retain independent stereo state through mute and loop", "[audio][architecture]") {
    const DeviceCatalog catalog{{&test::memory_fixture(), &test::pulse_fixture()}, "test.memory"};
    Project project{"Loop", 120'000, 10,
        {{{1}, "Left", {}, catalog.defaults("test.memory")},
         {{2}, "Right", {}, catalog.defaults("test.pulse")}},
        {{{1}, "Notes", {960}, {{{3}, {{}, {960}, 69, 100}}}}}, 2};
    project.patterns = {{{4}, "Main", {960}, {{{5}, "One", {1}, {1}}, {{6}, "Two", {2}, {1}}}}};
    project.pattern_placements = {{{7}, {4}, {}}, {{8}, {4}, {960}}};
    project.groups.push_back({{9}, "Shared"});
    for (auto& track : project.tracks) track.output = {9};
    project.tracks[0].mix.pan = -pan_limit;
    project.tracks[1].mix.pan = pan_limit;
    const auto full = prepare_playback(project, 48000, catalog, {}, true);
    REQUIRE(full.processors.size() == 1);
    REQUIRE(full.processors.front().events.size() == 4);
    CHECK(full.processors.front().events[2].frame == 24000);
    REQUIRE(full.voices.size() == 2);
    const auto loop = prepare_pattern_playback(project, {4}, pattern_loop_tempo(project, {4}, {}), 48000, catalog);
    REQUIRE(loop.looping);
    REQUIRE(loop.processors.front().events.size() == 2);
    const auto mix = prepare_mix(project, loop, true);
    project.tracks.front().mix.mute = true;
    const auto muted = prepare_mix(project, loop, true);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 128> l{}, r{};
    std::jthread callback([&] {
        mix_stereo(loop, muted, 0, l, r, *scratch);
        if (l.front() != 0 || r.front() == 0) return;
        mix_stereo(loop, mix, 128, l, r, *scratch);
    });
    callback.join();
    CHECK(l.front() == 0.25f);
    CHECK(r.front() != 0.0f);
    test::latency = 257;
    CHECK_THROWS_AS(prepare_playback(project, 48000, catalog), Error);
    test::latency = 7;
    for (unsigned i = 0; i < 32; ++i)
        project.sources.front().notes.push_back({{project.next_id++}, {{}, {960}, 70, 90}});
    CHECK_THROWS_AS(prepare_playback(project, 48000, catalog), Error);
}


TEST_CASE("Owner-bound processor operations cancel, retire and fail on their designated domains",
          "[architecture][audio][contract]") {
    using namespace std::chrono_literals;
    auto& t = test::trace;
    t.owner = std::this_thread::get_id();
    const DeviceCatalog catalog{{&test::affine_fixture()}, "test.affine"};
    auto source = std::make_shared<const Project>("Owner", 120'000, 4,
        std::vector<Track>{{{1}, "Track", {{{2}, "Clip", {}, {960}, {1}}}, catalog.defaults("test.affine")}},
        std::vector<MidiSource>{{{1}, "Notes", {960}, {{{3}, {{}, {960}, 69, 100}}}}}, 2);
    CHECK_THROWS_AS(prepare_playback(*source, 48000, catalog), Error);
    CHECK(t.attempts.load() == 0);
    ProcessorDomain domain;
    AudioJobs jobs(catalog);
    const auto wait = [&](auto condition, bool service = true) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!condition() && std::chrono::steady_clock::now() < deadline) {
            if (service) domain.service();
            std::this_thread::yield();
        }
        REQUIRE(condition());
    };
    const auto submit = [&](const char* id) {
        jobs.submit_render("a", id, {source, "host", 0, {}}, {48000, {}, true, &domain});
    };
    const auto drain = [&] { wait([&] { return jobs.idle() && !domain.outstanding(); }); };
    submit("queued");
    wait([&] { return domain.waiting() == 1; }, false);
    jobs.clear();
    drain();
    CHECK(t.attempts.load() == 0);

    t.fail_create = true;
    submit("fail-create");
    drain();
    CHECK(jobs.status("a", "fail-create", AudioJobKind::render).state == AudioJobState::failed);
    t.fail_create = false;
    t.fail_activation = true;
    submit("fail-activate");
    drain();
    CHECK(jobs.status("a", "fail-activate", AudioJobKind::render).state == AudioJobState::failed);
    CHECK(t.destroyed.load() == 1);
    CHECK(t.deactivated.load() == 0);
    t.fail_activation = false;
    t.hold = true;
    submit("cancel");
    wait([&] { return t.held_calls.load() != 0; });
    CHECK(jobs.cancel("a", "cancel", AudioJobKind::render).state == AudioJobState::cancelled);
    drain();
    CHECK(t.cancelled.load() == 1);
    t.hold = false;
    t.release_ms = 5;
    submit("valid");
    drain();
    CHECK(jobs.status("a", "valid", AudioJobKind::render).state == AudioJobState::completed);
    CHECK(t.processed.load() > 0);
    CHECK(t.acquired.load() == 3);
    CHECK(t.activated.load() == 1);
    CHECK(t.deactivated.load() == 1);
    CHECK(t.destroyed.load() == 3);
    CHECK(t.invalid.load() == 0);
    jobs.clear();
    const DeviceCatalog flexible{{&test::memory_fixture()}, "test.memory"};
    const auto config = flexible.defaults("test.memory");
    {
        std::array<ProcessorLease, ProcessorDomain::capacity + 1> leases{};
        for (std::size_t i = 0; i < ProcessorDomain::capacity; ++i)
            leases[i].acquire(test::memory_fixture(), config, {48000, 256, 2, true}, &domain, {});
        CHECK_THROWS_AS(leases.back().acquire(test::memory_fixture(), config,
                                              {48000, 256, 2, true}, &domain, {}), Error);
        CHECK(domain.outstanding() == ProcessorDomain::capacity);
    }
    drain();
}
