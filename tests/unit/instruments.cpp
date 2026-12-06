#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <algorithm>
#include <array>
#include <sstream>

namespace {

kj::Project test_project() {
    using namespace kj;
    return {"Instruments", 120'000, 6, {{{1}, "First", {{{2}, "Phrase", {}, {960}, {1}}}},
                                       {{3}, "Second", {{{4}, "Phrase", {}, {960}, {1}}}}},
            {{{1}, "Phrase", {960}, {{{5}, {{}, {960}, 69, 127}}}}}, 2};
}

} // namespace

TEST_CASE("Track instruments share notes and transact independently", "[unit][contract][persistence]") {
    using namespace kj;
    Session session(test_project());
    std::istringstream edit("KJ-EDIT 1\ntracks.set-instrument 1 1\ninstruments.set-parameter 1 0 2\n");
    const auto commands = read_batch(edit);
    const auto candidate = session.preview(0, commands);
    CHECK(session.snapshot().project->tracks.front().instrument.type == InstrumentType::reference_sine);
    CHECK(candidate.state.project->tracks.front().instrument.synth.waveform == Waveform::saw);
    CHECK(candidate.state.project->tracks.back().instrument.type == InstrumentType::reference_sine);
    REQUIRE(candidate.state.project->sources.size() == 1);
    const std::array<Command, 2> invalid{SetTrackInstrument{{3}, InstrumentType::poly_synth},
                                         SetSynthParameter{{3}, SynthParameter::release, 2001}};
    CHECK_THROWS_AS(session.commit(0, invalid), Error);
    CHECK(session.snapshot().revision == 0);
    const auto committed = session.commit(0, commands);
    std::stringstream storage;
    write_project(storage, *committed.state.project);
    CHECK(read_project(storage) == *candidate.state.project);
    CHECK(*session.undo(1).project == test_project());
    CHECK(*session.redo(2).project == *candidate.state.project);
}

TEST_CASE("Native oscillators and envelopes reconstruct a voice at any frame", "[audio]") {
    using namespace kj;
    Instrument instrument{InstrumentType::poly_synth, {Waveform::sine, 1000, 10, 10, 500, 100}};
    const auto prepare = [&](unsigned velocity) {
        return prepare_voice(instrument, 44'000, {{}, {960}, 69, velocity}, 0, 4400, true);
    };
    const auto sine = prepare(127);
    CHECK(sine.cycles_per_frame == Catch::Approx(0.01));
    CHECK(voice_sample(sine, 44'000, 25) == Catch::Approx(25.0 / 440));
    CHECK(voice_sample(sine, 44'000, 525) == Catch::Approx(1.0 - 0.5 * 85 / 440));
    CHECK(voice_sample(sine, 44'000, 1025) == Catch::Approx(0.5));
    CHECK(voice_sample(prepare(64), 44'000, 1025) == Catch::Approx(0.5 * 64 / 127));
    CHECK(sine.tail_end == 8800);
    CHECK(voice_sample(sine, 44'000, 4425) == Catch::Approx(0.5 * 4375 / 4400));
    instrument.synth.waveform = Waveform::square;
    const auto square = prepare(127);
    CHECK(voice_sample(square, 44'000, 1010) == Catch::Approx(0.5));
    CHECK(voice_sample(square, 44'000, 1010) != voice_sample(sine, 44'000, 1010));
    instrument.synth.waveform = Waveform::saw;
    CHECK(voice_sample(prepare(127), 44'000, 1010) == Catch::Approx(-0.4));
    instrument.synth.waveform = Waveform::triangle;
    CHECK(voice_sample(prepare(127), 44'000, 1010) == Catch::Approx(0.3));
}

TEST_CASE("Production render keeps separate overlapping occurrences and release tails", "[audio]") {
    using namespace kj;
    auto project = test_project();
    project.tracks.front().instrument.type = InstrumentType::poly_synth;
    const auto plan = prepare_playback(project, 48'000, true);
    REQUIRE(plan.voices.size() == 2);
    CHECK(plan.voices.front().end == 24'000);
    CHECK(plan.frames == 31'680);
    const auto full = render_production_signal(project, {});
    REQUIRE(full.audio.frame_count() == plan.frames);
    REQUIRE(full.audio.channels() == 2);
    CHECK(std::ranges::any_of(std::span(full.audio.stereo).subspan(48'000), [](auto sample) { return sample != 0; }));
    const auto excerpt = render_production_signal(project, {48'000, TickRange{{480}, {960}}});
    CHECK(std::ranges::equal(excerpt.audio.stereo, std::span(full.audio.stereo).subspan(24'000, 24'000)));
}
