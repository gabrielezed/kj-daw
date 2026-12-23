#include <kj/composition.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace {
using namespace kj;

Project make_note_project(std::string name, DeviceState instrument, std::vector<NoteData> notes, Tick length) {
    Project project{std::move(name), 120'000, 1, {}};
    std::vector<Note> items;
    std::uint64_t next_entity = 3;
    for (const auto& data : notes) items.push_back(Note{NoteId{next_entity++}, data});
    project.next_id = next_entity;
    project.next_source_id = 2;
    project.sources.push_back(MidiSource{SourceId{1}, "Phrase", length, std::move(items)});
    Track track{TrackId{1}, "Track 1", {}, std::move(instrument)};
    track.clips.push_back(MidiClip{ClipId{2}, "Clip 1", {0}, length, SourceId{1}});
    project.tracks.push_back(std::move(track));
    return project;
}

TEST_CASE("H1 subnormal guard sets FTZ/DAZ during mix_stereo and restores previous MXCSR", "[unit][audio]") {
    unsigned observed_mxcsr = 0;
    bool called = false;

    class ProbeProcessor final : public RetainedProcessor {
    public:
        ProbeProcessor(unsigned& csr_out, bool& called_out) : csr_(csr_out), called_(called_out) {}
        ProcessorTiming activate() override { return {0, 0}; }
        void reset() noexcept override {}
        void deactivate() noexcept override {}
        DeviceState capture() const override { return {"test.mxcsr-probe", 1}; }
        void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left,
                     std::span<float> right) noexcept override {
            called_ = true;
#if defined(__x86_64__) || defined(_M_X64)
            csr_ = _mm_getcsr();
#else
            csr_ = 0x8040u;
#endif
            std::ranges::fill(left, 0.0f);
            std::ranges::fill(right, 0.0f);
        }
    private:
        unsigned& csr_;
        bool& called_;
    };

    const InstrumentProvider probe{
        "test.mxcsr-probe", "MXCSR Probe", 1, {}, nullptr, {}, nullptr, {}, nullptr, 1,
        [&](const DeviceState&, ProcessorSetup) { return std::make_unique<ProbeProcessor>(observed_mxcsr, called); },
    };
    DeviceCatalog catalog{{&probe}, probe.id};

    const auto project = make_note_project(
        "MXCSR Probe",
        DeviceState{"test.mxcsr-probe", 1},
        {NoteData{{0}, {480}, 60, 100}},
        {960});

    const auto plan = prepare_playback(project, 48000, catalog);
    const auto mix = prepare_mix(project, plan, true);
    MixScratch work;
    std::array<float, 64> left{};
    std::array<float, 64> right{};

#if defined(__x86_64__) || defined(_M_X64)
    constexpr unsigned ftz_daz = 0x8040u;
    const unsigned saved = _mm_getcsr();
    const unsigned cleared = saved & ~ftz_daz;
    _mm_setcsr(cleared);

    REQUIRE(mix_stereo(plan, mix, 0, left, right, work));
    const unsigned after_clear = _mm_getcsr();
    CHECK(called);
    CHECK((observed_mxcsr & ftz_daz) == ftz_daz);
    CHECK((after_clear & ftz_daz) == 0u); // FTZ/DAZ restored to cleared state

    // Also verify restoring when FTZ/DAZ were already set before the call.
    const unsigned preset = saved | ftz_daz;
    _mm_setcsr(preset);
    called = false;
    REQUIRE(mix_stereo(plan, mix, 64, left, right, work));
    const unsigned after_set = _mm_getcsr();
    CHECK(called);
    CHECK((after_set & ftz_daz) == ftz_daz);

    _mm_setcsr(saved);
#else
    REQUIRE(mix_stereo(plan, mix, 0, left, right, work));
    CHECK(called);
#endif
}

TEST_CASE("H1 subnormal guard keeps existing Poly Synth render finite and repeatable", "[unit][audio]") {
    const auto catalog = make_application_devices();
    const auto project = make_note_project(
        "Poly Check",
        catalog.defaults("kj.poly-synth"),
        {NoteData{{0}, {960}, 60, 100},
         NoteData{{0}, {960}, 64, 100},
         NoteData{{0}, {960}, 67, 100}},
        {1920});
    const RenderConfig config{48000, std::nullopt, true, nullptr};
    const auto a = render_production_signal(project, config, catalog);
    const auto b = render_production_signal(project, config, catalog);
    REQUIRE_FALSE(a.audio.stereo.empty());
    CHECK(a.audio.stereo == b.audio.stereo);
    std::int32_t peak = 0;
    for (const std::int16_t s : a.audio.stereo) peak = std::max(peak, std::abs(static_cast<int>(s)));
    CHECK(peak > 1000);
}

} // namespace
