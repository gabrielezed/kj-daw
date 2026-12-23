#include <kj/api.hpp>
#include <kj/native/wave_synth.hpp>
#include <wave_synth/patch.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
using namespace kj::native::wave_synth_detail;

std::vector<std::string> expected_section_5_ids() {
    std::vector<std::string> ids;
    for (int n = 1; n <= 3; ++n) {
        const std::string p = "osc" + std::to_string(n) + "-";
        for (const char* suffix : {"on", "wave", "width", "position", "coarse", "fine",
                                   "level", "pan", "unison", "detune", "spread", "phase", "free"})
            ids.push_back(p + suffix);
    }
    for (const char* id : {"pm-3-2", "pm-3-1", "pm-2-1",
                           "sub-level", "sub-wave", "sub-octave", "sub-direct",
                           "noise-level", "noise-color",
                           "filter-type", "filter-cutoff", "filter-resonance",
                           "filter-drive", "filter-key", "filter-envelope"})
        ids.emplace_back(id);
    for (const char* prefix : {"amp", "env2", "env3"}) {
        for (const char* suffix : {"attack", "decay", "sustain", "release"})
            ids.push_back(std::string(prefix) + "-" + suffix);
        if (std::string_view(prefix) == "amp") ids.emplace_back("amp-velocity");
    }
    for (int n = 1; n <= 2; ++n) {
        const std::string p = "lfo" + std::to_string(n) + "-";
        for (const char* suffix : {"wave", "sync", "rate", "division", "scope", "phase", "fade"})
            ids.push_back(p + suffix);
    }
    for (int n = 1; n <= 8; ++n) {
        const std::string p = "mod" + std::to_string(n) + "-";
        for (const char* suffix : {"source", "target", "amount"})
            ids.push_back(p + suffix);
    }
    for (const char* id : {"play-mode", "voices", "glide", "tune", "level", "bend-range"})
        ids.emplace_back(id);
    return ids;
}

DeviceState state_with_extreme(const DeviceCatalog& catalog, const InstrumentProvider& provider, bool use_max) {
    auto state = catalog.defaults(provider.id);
    for (const auto& desc : provider.parameters) {
        ParameterValue value{};
        switch (desc.kind) {
        case ParameterKind::boolean:
            value = use_max;
            break;
        case ParameterKind::integer:
            value = static_cast<std::int32_t>(use_max ? desc.maximum : desc.minimum);
            break;
        case ParameterKind::choice:
            value = static_cast<std::int32_t>(use_max ? desc.maximum : desc.minimum);
            break;
        case ParameterKind::continuous:
            value = use_max ? desc.maximum : desc.minimum;
            break;
        }
        for (auto& entry : state.parameters) {
            if (entry.id == desc.id) entry.value = value;
        }
    }
    return catalog.effective(state);
}

TEST_CASE("Wave Synth declares exact section 5 descriptors, valid defaults and conditions", "[unit][contract][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};

    CHECK(std::string(provider.id) == "kj.wave-synth");
    CHECK(std::string(provider.name) == "Wave Synth");
    CHECK(provider.schema == 1u);
    CHECK(provider.post_note_seconds == 11u);
    REQUIRE(provider.create_processor != nullptr);
    REQUIRE(provider.validate != nullptr);

    const auto expected = expected_section_5_ids();
    REQUIRE(expected.size() == 111u);
    REQUIRE(provider.parameters.size() == 111u);

    std::set<std::string> actual_set;
    std::vector<std::string> actual_order;
    for (const auto& p : provider.parameters) {
        actual_set.insert(std::string(p.id));
        actual_order.emplace_back(p.id);
    }
    CHECK(actual_order == expected);
    CHECK(actual_set.size() == 111u);

    for (const auto& p : provider.parameters) {
        INFO("parameter: " << std::string(p.id));
        CHECK(valid_device_id(p.id));
        CHECK_FALSE(p.label.empty());
        CHECK_FALSE(p.group.empty());
        CHECK_FALSE(p.description.empty());
        CHECK(p.description.size() <= 160u);
        CHECK(valid_name(p.description));
        CHECK_NOTHROW(validate_parameter(p, p.initial));
        CHECK(p.step > 0.0);
        CHECK(find_parameter_index(p.id) < parameter_count);

        const bool is_release = (p.id == "amp-release" || p.id == "env2-release" || p.id == "env3-release");
        if (p.kind == ParameterKind::continuous) {
            CHECK(p.automatable == !is_release);
        } else {
            CHECK_FALSE(p.automatable);
        }
        const std::string id(p.id);
        const auto ends = [&](std::string_view suffix) { return id.ends_with(suffix); };
        CHECK(p.scale == (p.kind == ParameterKind::boolean || p.kind == ParameterKind::choice ? ParameterScale::normalized
                          : id == "filter-cutoff" || (id.starts_with("lfo") && ends("-rate")) ? ParameterScale::logarithmic
                          : ends("-attack") || ends("-decay") || ends("-release") || ends("-detune") || ends("-fade") || id == "glide"
                              ? ParameterScale::quadratic : ParameterScale::linear));

        for (const auto& cond : p.active_when) {
            INFO("condition target: " << std::string(cond.parameter));
            CHECK(actual_set.contains(std::string(cond.parameter)));
            CHECK(std::string(cond.parameter) != std::string(p.id));
            CHECK_FALSE(cond.values.empty());
        }
    }

    // Measure discovery payload added by Wave Synth.
    DeviceCatalog empty_catalog;
    std::ostringstream empty_out, with_synth_out;
    write_discovery(empty_out, empty_catalog, Discovery::routing);
    write_discovery(with_synth_out, catalog, Discovery::routing);
    const auto added_bytes = with_synth_out.str().size() - empty_out.str().size();
    INFO("Wave Synth discovery size delta: " << added_bytes << " bytes");
    CHECK(added_bytes > 10'000u);
    CHECK(added_bytes < 100'000u);
}

TEST_CASE("Wave Synth Patch converts defaults, minimums and maximums accurately", "[unit][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};

    // Defaults
    {
        const auto defaults = catalog.defaults(provider.id);
        const Patch p = patch_from_state(defaults);

        CHECK(p.osc[0].on);
        CHECK_FALSE(p.osc[1].on);
        CHECK_FALSE(p.osc[2].on);
        for (std::size_t i = 0; i < 3; ++i) {
            CHECK(p.osc[i].wave == WaveShape::saw);
            CHECK(p.osc[i].width == Catch::Approx(0.5f));
            CHECK(p.osc[i].position == Catch::Approx(0.0f));
            CHECK(p.osc[i].coarse == 0);
            CHECK(p.osc[i].fine == Catch::Approx(0.0f));
            CHECK(p.osc[i].level == Catch::Approx(0.64f)); // (80/100)^2
            CHECK(p.osc[i].pan == Catch::Approx(0.0f));
            CHECK(p.osc[i].unison == 1);
            CHECK(p.osc[i].detune == Catch::Approx(12.0f));
            CHECK(p.osc[i].spread == Catch::Approx(0.5f));
            CHECK(p.osc[i].phase == Catch::Approx(0.0f));
            CHECK_FALSE(p.osc[i].free_phase);
        }
        CHECK(p.pm_3_2 == Catch::Approx(0.0f));
        CHECK(p.pm_3_1 == Catch::Approx(0.0f));
        CHECK(p.pm_2_1 == Catch::Approx(0.0f));

        CHECK(p.sub.level == Catch::Approx(0.0f));
        CHECK(p.sub.wave == SubWave::sine);
        CHECK(p.sub.octave == -1);
        CHECK_FALSE(p.sub.direct);
        CHECK(p.noise.level == Catch::Approx(0.0f));
        CHECK(p.noise.color == Catch::Approx(0.0f));

        CHECK(p.filter.type == FilterType::low_12);
        CHECK(p.filter.cutoff_hz == Catch::Approx(20000.0f));
        CHECK(p.filter.resonance == Catch::Approx(0.1f));
        CHECK(resonance_to_q(p.filter.resonance) == Catch::Approx(0.5f * std::pow(40.0f, 0.1f)));
        CHECK(p.filter.drive_db == Catch::Approx(0.0f));
        CHECK(p.filter.key_track == Catch::Approx(0.0f));
        CHECK(p.filter.env_st == Catch::Approx(0.0f));

        for (const auto& env : {p.amp, p.env2, p.env3}) {
            CHECK(env.attack_ms == Catch::Approx(2.0f));
            CHECK(env.decay_ms == Catch::Approx(300.0f));
            CHECK(env.sustain == Catch::Approx(0.8f));
            CHECK(env.release_ms == Catch::Approx(200.0f));
        }
        CHECK(p.amp_velocity == Catch::Approx(0.6f));

        for (std::size_t i = 0; i < 2; ++i) {
            CHECK(p.lfo[i].wave == LfoWave::sine);
            CHECK_FALSE(p.lfo[i].sync);
            CHECK(p.lfo[i].rate_hz == Catch::Approx(2.0f));
            CHECK(p.lfo[i].division == LfoDivision::quarter);
            CHECK(p.lfo[i].scope == LfoScope::per_note);
            CHECK(p.lfo[i].phase == Catch::Approx(0.0f));
            CHECK(p.lfo[i].fade_ms == Catch::Approx(0.0f));
        }

        for (std::size_t i = 0; i < 8; ++i) {
            CHECK(p.mod[i].source == ModSource::off);
            CHECK(p.mod[i].target == ModTarget::filter_cutoff);
            CHECK(p.mod[i].amount == Catch::Approx(0.0f));
        }

        CHECK(p.play_mode == PlayMode::poly);
        CHECK(p.voices == 16);
        CHECK(p.glide_ms == Catch::Approx(0.0f));
        CHECK(p.tune_ct == Catch::Approx(0.0f));
        CHECK(p.level_db == Catch::Approx(-12.0f));
        CHECK(p.output_gain == Catch::Approx(std::pow(10.0f, -12.0f / 20.0f)));
        CHECK(p.bend_range == 2);
    }

    // Minimums
    {
        const auto min_state = state_with_extreme(catalog, provider, false);
        const Patch p = patch_from_state(min_state);

        for (std::size_t i = 0; i < 3; ++i) {
            CHECK_FALSE(p.osc[i].on);
            CHECK(p.osc[i].wave == WaveShape::sine);
            CHECK(p.osc[i].width == Catch::Approx(0.01f));
            CHECK(p.osc[i].position == Catch::Approx(0.0f));
            CHECK(p.osc[i].coarse == -48);
            CHECK(p.osc[i].fine == Catch::Approx(-100.0f));
            CHECK(p.osc[i].level == Catch::Approx(0.0f));
            CHECK(p.osc[i].pan == Catch::Approx(-1.0f));
            CHECK(p.osc[i].unison == 1);
            CHECK(p.osc[i].detune == Catch::Approx(0.0f));
            CHECK(p.osc[i].spread == Catch::Approx(0.0f));
            CHECK(p.osc[i].phase == Catch::Approx(0.0f));
            CHECK_FALSE(p.osc[i].free_phase);
        }
        CHECK(p.pm_3_2 == Catch::Approx(0.0f));
        CHECK(p.pm_3_1 == Catch::Approx(0.0f));
        CHECK(p.pm_2_1 == Catch::Approx(0.0f));

        CHECK(p.sub.level == Catch::Approx(0.0f));
        CHECK(p.sub.wave == SubWave::sine);
        CHECK(p.sub.octave == -2);
        CHECK_FALSE(p.sub.direct);
        CHECK(p.noise.level == Catch::Approx(0.0f));
        CHECK(p.noise.color == Catch::Approx(0.0f));

        CHECK(p.filter.type == FilterType::off);
        CHECK(p.filter.cutoff_hz == Catch::Approx(20.0f));
        CHECK(p.filter.resonance == Catch::Approx(0.0f));
        CHECK(resonance_to_q(p.filter.resonance) == Catch::Approx(0.5f));
        CHECK(p.filter.drive_db == Catch::Approx(0.0f));
        CHECK(p.filter.key_track == Catch::Approx(0.0f));
        CHECK(p.filter.env_st == Catch::Approx(-96.0f));

        for (const auto& env : {p.amp, p.env2, p.env3}) {
            CHECK(env.attack_ms == Catch::Approx(0.0f));
            CHECK(env.decay_ms == Catch::Approx(0.0f));
            CHECK(env.sustain == Catch::Approx(0.0f));
            CHECK(env.release_ms == Catch::Approx(0.0f));
        }
        CHECK(p.amp_velocity == Catch::Approx(0.0f));

        for (std::size_t i = 0; i < 2; ++i) {
            CHECK(p.lfo[i].wave == LfoWave::sine);
            CHECK_FALSE(p.lfo[i].sync);
            CHECK(p.lfo[i].rate_hz == Catch::Approx(0.01f));
            CHECK(p.lfo[i].division == LfoDivision::bars_4);
            CHECK(p.lfo[i].scope == LfoScope::per_note);
            CHECK(p.lfo[i].phase == Catch::Approx(0.0f));
            CHECK(p.lfo[i].fade_ms == Catch::Approx(0.0f));
        }
        for (std::size_t i = 0; i < 8; ++i) {
            CHECK(p.mod[i].source == ModSource::off);
            CHECK(p.mod[i].target == ModTarget::all_pitch);
            CHECK(p.mod[i].amount == Catch::Approx(-1.0f));
        }

        CHECK(p.play_mode == PlayMode::poly);
        CHECK(p.voices == 1);
        CHECK(p.glide_ms == Catch::Approx(0.0f));
        CHECK(p.tune_ct == Catch::Approx(-100.0f));
        CHECK(p.level_db == Catch::Approx(-60.0f));
        CHECK(p.output_gain == 0.0f);
        CHECK(p.bend_range == 0);
    }

    // Maximums
    {
        const auto max_state = state_with_extreme(catalog, provider, true);
        const Patch p = patch_from_state(max_state);

        for (std::size_t i = 0; i < 3; ++i) {
            CHECK(p.osc[i].on);
            CHECK(p.osc[i].wave == WaveShape::user);
            CHECK(p.osc[i].width == Catch::Approx(0.99f));
            CHECK(p.osc[i].position == Catch::Approx(1.0f));
            CHECK(p.osc[i].coarse == 48);
            CHECK(p.osc[i].fine == Catch::Approx(100.0f));
            CHECK(p.osc[i].level == Catch::Approx(1.0f));
            CHECK(p.osc[i].pan == Catch::Approx(1.0f));
            CHECK(p.osc[i].unison == 8);
            CHECK(p.osc[i].detune == Catch::Approx(100.0f));
            CHECK(p.osc[i].spread == Catch::Approx(1.0f));
            CHECK(p.osc[i].phase == Catch::Approx(1.0f));
            CHECK(p.osc[i].free_phase);
        }
        CHECK(p.pm_3_2 == Catch::Approx(2.0f));
        CHECK(p.pm_3_1 == Catch::Approx(2.0f));
        CHECK(p.pm_2_1 == Catch::Approx(2.0f));

        CHECK(p.sub.level == Catch::Approx(1.0f));
        CHECK(p.sub.wave == SubWave::square);
        CHECK(p.sub.octave == -1);
        CHECK(p.sub.direct);
        CHECK(p.noise.level == Catch::Approx(1.0f));
        CHECK(p.noise.color == Catch::Approx(1.0f));

        CHECK(p.filter.type == FilterType::notch);
        CHECK(p.filter.cutoff_hz == Catch::Approx(20000.0f));
        CHECK(p.filter.resonance == Catch::Approx(1.0f));
        CHECK(resonance_to_q(p.filter.resonance) == Catch::Approx(20.0f));
        CHECK(p.filter.drive_db == Catch::Approx(24.0f));
        CHECK(p.filter.key_track == Catch::Approx(1.0f));
        CHECK(p.filter.env_st == Catch::Approx(96.0f));

        for (const auto& env : {p.amp, p.env2, p.env3}) {
            CHECK(env.attack_ms == Catch::Approx(10000.0f));
            CHECK(env.decay_ms == Catch::Approx(10000.0f));
            CHECK(env.sustain == Catch::Approx(1.0f));
            CHECK(env.release_ms == Catch::Approx(10000.0f));
        }
        CHECK(p.amp_velocity == Catch::Approx(1.0f));

        for (std::size_t i = 0; i < 2; ++i) {
            CHECK(p.lfo[i].wave == LfoWave::random);
            CHECK(p.lfo[i].sync);
            CHECK(p.lfo[i].rate_hz == Catch::Approx(40.0f));
            CHECK(p.lfo[i].division == LfoDivision::thirtysecond_triplet);
            CHECK(p.lfo[i].scope == LfoScope::shared);
            CHECK(p.lfo[i].phase == Catch::Approx(1.0f));
            CHECK(p.lfo[i].fade_ms == Catch::Approx(5000.0f));
        }
        for (std::size_t i = 0; i < 8; ++i) {
            CHECK(p.mod[i].source == ModSource::pressure);
            CHECK(p.mod[i].target == ModTarget::lfo2_rate);
            CHECK(p.mod[i].amount == Catch::Approx(1.0f));
        }

        CHECK(p.play_mode == PlayMode::legato);
        CHECK(p.voices == 32);
        CHECK(p.glide_ms == Catch::Approx(2000.0f));
        CHECK(p.tune_ct == Catch::Approx(100.0f));
        CHECK(p.level_db == Catch::Approx(12.0f));
        CHECK(p.output_gain == Catch::Approx(std::pow(10.0f, 12.0f / 20.0f)));
        CHECK(p.bend_range == 48);
    }

    // Percentage level quadratic curve at 50% -> 0.25 amplitude, PM at 50% -> 0.5 cycles
    {
        auto state = catalog.defaults(provider.id);
        for (auto& entry : state.parameters) {
            if (entry.id == "osc1-level" || entry.id == "sub-level" || entry.id == "noise-level" ||
                entry.id == "pm-3-2")
                entry.value = 50.0;
        }
        const Patch p = patch_from_state(catalog.effective(state));
        CHECK(p.osc[0].level == Catch::Approx(0.25f));
        CHECK(p.sub.level == Catch::Approx(0.25f));
        CHECK(p.noise.level == Catch::Approx(0.25f));
        CHECK(p.pm_3_2 == Catch::Approx(0.5f));
    }
}

TEST_CASE("Wave Synth rejects non-empty opaque state and runs processor lifecycle", "[unit][contract][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};

    auto state = catalog.defaults(provider.id);
    CHECK_NOTHROW(catalog.effective(state));

    state.opaque = DeviceBlob({0x01, 0x02});
    CHECK_THROWS_AS(catalog.effective(state), Error);

    auto proc = provider.create_processor(catalog.defaults(provider.id), {48000, 256, 2, true});
    REQUIRE(proc != nullptr);
    proc->prepare({});
    const auto timing = proc->activate();
    CHECK(timing.latency == 0u);
    CHECK(timing.tail > 0);
    std::array<float, 64> left{};
    std::array<float, 64> right{};
    left.fill(1.0f);
    right.fill(-1.0f);
    // Idle block with no notes outputs silence.
    proc->process({0, {0}, 120000, 4, 4, false, {}}, {}, left, right);
    CHECK(std::ranges::all_of(left, [](float x) { return x == 0.0f; }));
    CHECK(std::ranges::all_of(right, [](float x) { return x == 0.0f; }));
    // Note-on produces finite, non-silent stereo audio.
    const std::array<ProcessorEvent, 1> events{{{0, 60, 100, 1, true}}};
    proc->process({64, {2}, 120000, 4, 4, false, {}}, events, left, right);
    CHECK(std::ranges::all_of(left, [](float x) { return std::isfinite(x); }));
    CHECK(std::ranges::any_of(left, [](float x) { return std::abs(x) > 1e-4f; }));
    CHECK(std::ranges::any_of(right, [](float x) { return std::abs(x) > 1e-4f; }));
    proc->reset();
    proc->clear();
    CHECK(proc->capture() == catalog.defaults(provider.id));
    proc->deactivate();
}

} // namespace
