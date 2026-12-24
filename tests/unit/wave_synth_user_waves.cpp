#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/native/wave_synth.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>
#include <wave_synth/tables.hpp>
#include <wave_synth/user_waves.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <numbers>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
using namespace kj::native::wave_synth_detail;
namespace fs = std::filesystem;

std::vector<Command> parse_batch(const std::string& text) {
    std::istringstream in("KJ-EDIT 1\n" + text);
    return read_batch(in);
}

double midi_to_hz(int midi_note) noexcept {
    return 440.0 * std::exp2((static_cast<double>(midi_note) - 69.0) / 12.0);
}

// Independent Blackman-Harris spectrum analyzer for user-wave aliasing checks.
struct UserWaveAnalyzer {
    std::size_t size{};
    std::vector<double> window;
    std::vector<std::size_t> bit_rev;
    std::vector<std::complex<double>> twiddles;

    explicit UserWaveAnalyzer(std::size_t n) : size(n), window(n), bit_rev(n), twiddles(n / 2) {
        constexpr double a0 = 0.35875;
        constexpr double a1 = 0.48829;
        constexpr double a2 = 0.14128;
        constexpr double a3 = 0.01168;
        const double inv_nm1 = 1.0 / static_cast<double>(n - 1);
        for (std::size_t i = 0; i < n; ++i) {
            const double t = 2.0 * std::numbers::pi * static_cast<double>(i) * inv_nm1;
            window[i] = a0 - a1 * std::cos(t) + a2 * std::cos(2.0 * t) - a3 * std::cos(3.0 * t);
        }
        unsigned bits = 0;
        while ((std::size_t{1} << bits) < n) ++bits;
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t r = 0;
            for (unsigned b = 0; b < bits; ++b)
                if ((i >> b) & 1u) r |= std::size_t{1} << (bits - 1u - b);
            bit_rev[i] = r;
        }
        for (std::size_t k = 0; k < n / 2; ++k) {
            const double angle = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n);
            twiddles[k] = std::complex<double>(std::cos(angle), std::sin(angle));
        }
    }

    double measure_aliasing_db(const std::vector<float>& samples, double f0, unsigned rate) const {
        std::vector<std::complex<double>> buf(size);
        for (std::size_t i = 0; i < size; ++i)
            buf[bit_rev[i]] = std::complex<double>(static_cast<double>(samples[i]) * window[i], 0.0);

        for (std::size_t len = 2; len <= size; len <<= 1) {
            const std::size_t half = len >> 1;
            const std::size_t step = size / len;
            for (std::size_t i = 0; i < size; i += len) {
                for (std::size_t j = 0; j < half; ++j) {
                    const auto u = buf[i + j];
                    const auto v = buf[i + j + half] * twiddles[j * step];
                    buf[i + j] = u + v;
                    buf[i + j + half] = u - v;
                }
            }
        }

        std::vector<double> mag(size / 2 + 1);
        for (std::size_t k = 0; k <= size / 2; ++k) mag[k] = std::abs(buf[k]);

        const double bin_hz = static_cast<double>(rate) / static_cast<double>(size);
        const double nyquist = 0.5 * static_cast<double>(rate);
        constexpr double lobe_bins = 4.5;
        const auto bin_lo = [&](double freq) -> std::size_t {
            const double b = freq / bin_hz - lobe_bins;
            return b <= 0.0 ? 0u : static_cast<std::size_t>(std::floor(b));
        };
        const auto bin_hi = [&](double freq) -> std::size_t {
            const double b = freq / bin_hz + lobe_bins;
            return std::min(mag.size() - 1u, static_cast<std::size_t>(std::ceil(b)));
        };

        double fundamental = 0.0;
        for (std::size_t b = bin_lo(f0); b <= bin_hi(f0); ++b) fundamental = std::max(fundamental, mag[b]);
        if (fundamental <= 0.0) return 0.0;

        std::vector<bool> harmonic_mask(mag.size(), false);
        for (std::size_t b = 0; b <= std::min<std::size_t>(5u, mag.size() - 1u); ++b) harmonic_mask[b] = true;
        for (int k = 1;; ++k) {
            const double hf = f0 * static_cast<double>(k);
            if (hf >= nyquist) break;
            for (std::size_t b = bin_lo(hf); b <= bin_hi(hf); ++b) harmonic_mask[b] = true;
        }

        const std::size_t max_bin = std::min(mag.size() - 1u, static_cast<std::size_t>(std::floor(20000.0 / bin_hz)));
        double worst_alias = 1e-12;
        for (std::size_t b = 0; b <= max_bin; ++b) {
            if (!harmonic_mask[b]) worst_alias = std::max(worst_alias, mag[b]);
        }
        return 20.0 * std::log10(worst_alias / fundamental);
    }
};

std::string query_json(const Project& project, const DeviceCatalog& catalog, std::uint64_t track,
                       std::string_view operation, std::string_view args) {
    std::ostringstream out;
    write_device_query(out, project, catalog, track, 0, operation, args);
    return out.str();
}

TEST_CASE("Wave Synth user wave operations fit in 160 bytes and pass public draw, readback, render, undo and reopen",
          "[contract][audio][persistence][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();

    // 1. Verify longest encoded arguments for every operation fit within 160 bytes.
    {
        const std::array<std::pair<std::string_view, std::vector<DeviceParameter>>, 7> worst_cases{{
            {"wave-set-points", {
                {"wave", std::int32_t{7}}, {"first", std::int32_t{248}}, {"count", std::int32_t{8}},
                {"p0", std::int32_t{-1000}}, {"p1", std::int32_t{-1000}}, {"p2", std::int32_t{-1000}}, {"p3", std::int32_t{-1000}},
                {"p4", std::int32_t{-1000}}, {"p5", std::int32_t{-1000}}, {"p6", std::int32_t{-1000}}, {"p7", std::int32_t{-1000}},
            }},
            {"wave-set-harmonics", {
                {"wave", std::int32_t{7}}, {"first", std::int32_t{120}}, {"count", std::int32_t{8}},
                {"a0", 0.123456}, {"a1", 0.123456}, {"a2", 0.123456}, {"a3", 0.123456},
                {"a4", 0.123456}, {"a5", 0.123456}, {"a6", 0.123456}, {"a7", 0.123456},
            }},
            {"wave-set-phases", {
                {"wave", std::int32_t{7}}, {"first", std::int32_t{120}}, {"count", std::int32_t{8}},
                {"p0", 359.9999}, {"p1", 359.9999}, {"p2", 359.9999}, {"p3", 359.9999},
                {"p4", 359.9999}, {"p5", 359.9999}, {"p6", 359.9999}, {"p7", 359.9999},
            }},
            {"wave-copy", {{"wave", std::int32_t{7}}, {"source", std::int32_t{4}}, {"from", std::int32_t{6}}}},
            {"wave-set-count", {{"count", std::int32_t{8}}}},
            {"wave-points", {{"wave", std::int32_t{7}}, {"first", std::int32_t{248}}}},
            {"wave-harmonics", {{"wave", std::int32_t{7}}, {"first", std::int32_t{120}}, {"part", std::int32_t{1}}}},
        }};
        for (const auto& [op_id, args] : worst_cases) {
            const auto& op = provider_operation(provider, op_id);
            const std::string encoded = encode_operation_arguments(args);
            INFO("op=" << std::string(op_id) << " len=" << encoded.size() << " encoded=" << encoded);
            CHECK(encoded.size() <= 160u);
            const auto decoded = decode_operation_arguments(op, encoded);
            CHECK(decoded.size() == op.arguments.size());
        }
    }

    // 2. End-to-end public draw in one batch (32 commands), exact readback, render, single-step undo, save & reopen.
    const fs::path dir = fs::temp_directory_path() / ("kj-wave-synth-user-waves-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    REQUIRE(fs::create_directory(dir));
    struct Cleanup {
        fs::path p;
        ~Cleanup() { std::error_code ignore; fs::remove_all(p, ignore); }
    } cleanup{dir};

    Session session(Project{"User Waves E2E", 120'000, 1, {}}, catalog);
    const auto setup = session.commit(0, parse_batch(
        "tracks.add \"Lead\"\n"
        "sources.add \"Phrase\" 1920\n"));
    const auto track = setup.created.front();
    const auto source = setup.created_sources.front();

    const auto assign = session.commit(setup.state.revision, parse_batch(
        "devices.assign-instrument " + std::to_string(track) + " \"kj.wave-synth\"\n"
        "devices.set-parameter " + std::to_string(track) + " \"osc1-wave\" \"i:4\"\n"
        "devices.set-parameter " + std::to_string(track) + " \"osc1-position\" \"f:0\"\n"
        "sources.add-note " + std::to_string(source.value) + " 0 960 60 110\n"
        "clips.place-source " + std::to_string(source.value) + " " + std::to_string(track) + " \"Phrase\" 0\n"));

    // Empty opaque state renders the built-in Sine at position=0.
    const auto before_draw_audio = render_production_signal(
        *assign.state.project, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    REQUIRE_FALSE(before_draw_audio.empty());

    // Build a custom 256-point waveform in one atomic batch (32 commands of 8 points).
    std::array<std::int16_t, user_wave_points> drawn{};
    for (std::size_t n = 0; n < user_wave_points; ++n) {
        const double t = static_cast<double>(n) / static_cast<double>(user_wave_points);
        const double v = 0.65 * std::sin(2.0 * std::numbers::pi * t)
                       + 0.35 * std::sin(6.0 * std::numbers::pi * t + 0.4)
                       - 0.20 * std::cos(10.0 * std::numbers::pi * t);
        drawn[n] = static_cast<std::int16_t>(std::clamp<long long>(std::llround(v * 800.0), -1000, 1000));
    }

    std::string draw_batch;
    for (std::size_t first = 0; first < user_wave_points; first += 8u) {
        std::string args = "wave=i:0,first=i:" + std::to_string(first) + ",count=i:8";
        for (std::size_t j = 0; j < 8u; ++j)
            args += ",p" + std::to_string(j) + "=i:" + std::to_string(drawn[first + j]);
        REQUIRE(args.size() <= 160u);
        draw_batch += "devices.invoke " + std::to_string(track) + " \"wave-set-points\" \"" + args + "\"\n";
    }

    // Preview + commit in one step.
    const auto preview = session.preview(assign.state.revision, parse_batch(draw_batch));
    const auto preview_audio = render_production_signal(
        *preview.state.project, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    const auto committed = session.commit(assign.state.revision, parse_batch(draw_batch));
    const auto drawn_audio = render_production_signal(
        *committed.state.project, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    CHECK(drawn_audio == preview_audio);
    CHECK(drawn_audio != before_draw_audio);

    // Read every point back through the public device query and verify exact equality + form = Points (0).
    for (std::size_t first = 0; first < user_wave_points; first += 8u) {
        const auto reply = query_json(*committed.state.project, catalog, track, "wave-points",
                                      "wave=i:0,first=i:" + std::to_string(first));
        CHECK(reply.find("\"form\":0") != std::string::npos);
        CHECK(reply.find("\"waves\":2") != std::string::npos);
        for (std::size_t j = 0; j < 8u; ++j) {
            const std::string expected = "\"p" + std::to_string(j) + "\":" + std::to_string(drawn[first + j]);
            CHECK(reply.find(expected) != std::string::npos);
        }
    }

    // Save & reopen produces bit-identical audio.
    const fs::path file = dir / "user-waves.kj";
    save_project(file, *committed.state.project);
    const Project reopened = load_project(file);
    CHECK(reopened.tracks.front().instrument == committed.state.project->tracks.front().instrument);
    const auto reopened_audio = render_production_signal(
        reopened, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    CHECK(reopened_audio == drawn_audio);

    // Undo in ONE step restores the pre-draw empty opaque state and audio.
    const auto undone = session.undo(committed.state.revision);
    CHECK(undone.project->tracks.front().instrument.opaque.empty());
    const auto undone_audio = render_production_signal(
        *undone.project, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    CHECK(undone_audio == before_draw_audio);

    // Redo restores the drawn wave identically.
    const auto redone = session.redo(undone.revision);
    const auto redone_audio = render_production_signal(
        *redone.project, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    CHECK(redone_audio == drawn_audio);
}

TEST_CASE("Wave Synth harmonics, phases, copy, count and morphing across 1 to 8 waves",
          "[unit][contract][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    Session session(Project{"Harmonics & Morph", 120'000, 1, {}}, catalog);
    const auto setup = session.commit(0, parse_batch(
        "tracks.add \"Synth\"\n"
        "sources.add \"Note\" 1920\n"));
    const auto track = setup.created.front();
    const auto source = setup.created_sources.front();

    auto rev = session.commit(setup.state.revision, parse_batch(
        "devices.assign-instrument " + std::to_string(track) + " \"kj.wave-synth\"\n"
        "devices.set-parameter " + std::to_string(track) + " \"osc1-wave\" \"i:4\"\n"
        "devices.set-parameter " + std::to_string(track) + " \"filter-type\" \"i:0\"\n"
        "sources.add-note " + std::to_string(source.value) + " 0 960 60 110\n"
        "clips.place-source " + std::to_string(source.value) + " " + std::to_string(track) + " \"Note\" 0\n")).state.revision;

    // Expand to 8 waves, fill with distinct shapes, edit harmonics & phases, copy wave-to-wave.
    rev = session.commit(rev, parse_batch(
        "devices.invoke " + std::to_string(track) + " \"wave-set-count\" \"count=i:8\"\n"
        "devices.invoke " + std::to_string(track) + " \"wave-copy\" \"wave=i:2,source=i:1,from=i:0\"\n"
        "devices.invoke " + std::to_string(track) + " \"wave-copy\" \"wave=i:3,source=i:3,from=i:0\"\n"
        "devices.invoke " + std::to_string(track) + " \"wave-set-harmonics\" \"wave=i:4,first=i:0,count=i:4,a0=f:1,a1=f:0.5,a2=f:0.25,a3=f:0.125\"\n"
        "devices.invoke " + std::to_string(track) + " \"wave-set-phases\" \"wave=i:4,first=i:0,count=i:4,p0=f:0,p1=f:45,p2=f:90,p3=f:180\"\n"
        "devices.invoke " + std::to_string(track) + " \"wave-copy\" \"wave=i:7,source=i:4,from=i:4\"\n")).state.revision;

    // Exact harmonic amplitude & phase readback on wave 4 and copied wave 7.
    for (const int w : {4, 7}) {
        const auto amp_json = query_json(*session.snapshot().project, catalog, track, "wave-harmonics",
                                         "wave=i:" + std::to_string(w) + ",first=i:0,part=i:0");
        CHECK(amp_json.find("\"form\":1") != std::string::npos);
        CHECK(amp_json.find("\"waves\":8") != std::string::npos);
        CHECK(amp_json.find("\"v0\":1") != std::string::npos);
        CHECK(amp_json.find("\"v1\":0.5") != std::string::npos);
        CHECK(amp_json.find("\"v2\":0.25") != std::string::npos);
        CHECK(amp_json.find("\"v3\":0.125") != std::string::npos);

        const auto ph_json = query_json(*session.snapshot().project, catalog, track, "wave-harmonics",
                                        "wave=i:" + std::to_string(w) + ",first=i:0,part=i:1");
        CHECK(ph_json.find("\"v0\":0") != std::string::npos);
        CHECK(ph_json.find("\"v1\":45") != std::string::npos);
        CHECK(ph_json.find("\"v2\":90") != std::string::npos);
        CHECK(ph_json.find("\"v3\":180") != std::string::npos);
    }

    // Morphing position across 8 waves produces distinct renders at 0%, 50%, 100%.
    const auto render_at_pos = [&](double pos) {
        auto copy = *session.snapshot().project;
        for (auto& p : copy.tracks.front().instrument.parameters)
            if (p.id == "osc1-position") p.value = pos;
        return render_production_signal(copy, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    };
    const auto audio_0 = render_at_pos(0.0);
    const auto audio_50 = render_at_pos(50.0);
    const auto audio_100 = render_at_pos(100.0);
    CHECK(audio_0 != audio_50);
    CHECK(audio_50 != audio_100);
    CHECK(audio_0 != audio_100);

    // Converting harmonics wave 4 to points by writing one point preserves form switch and wave content.
    rev = session.commit(rev, parse_batch(
        "devices.invoke " + std::to_string(track) + " \"wave-set-points\" \"wave=i:4,first=i:0,count=i:1,p0=i:0\"\n")).state.revision;
    const auto pts_json = query_json(*session.snapshot().project, catalog, track, "wave-points", "wave=i:4,first=i:0");
    CHECK(pts_json.find("\"form\":0") != std::string::npos);

    // Converting points wave 4 back to harmonics via wave-set-harmonics switches form back to 1.
    rev = session.commit(rev, parse_batch(
        "devices.invoke " + std::to_string(track) + " \"wave-set-harmonics\" \"wave=i:4,first=i:0,count=i:1,a0=f:0.8\"\n")).state.revision;
    const auto back_json = query_json(*session.snapshot().project, catalog, track, "wave-harmonics",
                                      "wave=i:4,first=i:0,part=i:0");
    CHECK(back_json.find("\"form\":1") != std::string::npos);
    CHECK(back_json.find("\"v0\":0.8") != std::string::npos);

    // Shrinking wave count to 1 works cleanly and rejects wave=1 afterward.
    rev = session.commit(rev, parse_batch(
        "devices.invoke " + std::to_string(track) + " \"wave-set-count\" \"count=i:1\"\n")).state.revision;
    const auto single_audio = render_at_pos(100.0);
    CHECK(std::ranges::all_of(single_audio, [](float x) { return std::isfinite(x); }));
    CHECK(std::ranges::any_of(single_audio, [](float x) { return std::abs(x) > 1e-4f; }));
    CHECK_THROWS_AS(session.preview(rev, parse_batch(
        "devices.invoke " + std::to_string(track) + " \"wave-set-points\" \"wave=i:1,first=i:0,count=i:1,p0=i:0\"\n")), Error);
    CHECK_THROWS_AS(query_json(*session.snapshot().project, catalog, track, "wave-points", "wave=i:1,first=i:0"), Error);
    CHECK_THROWS_AS(session.preview(rev, parse_batch(
        "devices.invoke " + std::to_string(track) + " \"wave-set-points\" \"wave=i:0,first=i:252,count=i:8,p0=i:0\"\n")), Error);
    CHECK_THROWS_AS(session.preview(rev, parse_batch(
        "devices.invoke " + std::to_string(track) + " \"wave-set-harmonics\" \"wave=i:0,first=i:124,count=i:8,a0=f:0\"\n")), Error);
}

TEST_CASE("Wave Synth silent and constant user waves give exact silence without NaN",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();

    const auto check_silence = [&](const UserWave& wave) {
        UserWaveBank bank{};
        bank.count = 1;
        bank.waves[0] = wave;

        const auto built = build_user_wave_tables(48000, wave);
        REQUIRE(built != nullptr);
        for (const float s : built->storage) {
            CHECK(std::isfinite(s));
            CHECK(s == 0.0f);
        }

        auto state = catalog.defaults(provider.id);
        for (auto& p : state.parameters) {
            if (p.id == "osc1-wave") p.value = std::int32_t{4};
            if (p.id == "filter-type") p.value = std::int32_t{0};
        }
        state.opaque = encode_user_waves(bank);
        REQUIRE_NOTHROW(catalog.effective(state));

        auto proc = provider.create_processor(catalog.effective(state), {48000, 256, 2, true});
        proc->prepare({});
        proc->activate();
        std::array<float, 256> left{}, right{};
        const std::array<ProcessorEvent, 1> ev{{{0, 60, 127, 1, true}}};
        proc->process({0, {0}, 120000, 4, 4, false, {}}, ev, left, right);
        for (std::size_t i = 0; i < 256u; ++i) {
            CHECK(std::isfinite(left[i]));
            CHECK(std::isfinite(right[i]));
            CHECK(left[i] == 0.0f);
            CHECK(right[i] == 0.0f);
        }
        proc->deactivate();
    };

    // 1. All-zero points wave
    UserWave zero_pts{};
    zero_pts.form = UserWaveForm::points;
    check_silence(zero_pts);

    // 2. Constant positive DC points wave (+500)
    UserWave dc_pos{};
    dc_pos.form = UserWaveForm::points;
    dc_pos.points.fill(500);
    check_silence(dc_pos);

    // 3. Constant negative DC points wave (-1000)
    UserWave dc_neg{};
    dc_neg.form = UserWaveForm::points;
    dc_neg.points.fill(-1000);
    check_silence(dc_neg);

    // 4. All-zero harmonics wave
    UserWave zero_harms{};
    zero_harms.form = UserWaveForm::harmonics;
    check_silence(zero_harms);
}

TEST_CASE("Wave Synth edited user waves stay below -78 dB aliasing from A0 to G8",
          "[unit][audio][wave-synth]") {
    const UserWaveAnalyzer fft_16k(16384);
    const UserWaveAnalyzer fft_8k(8192);
    const UserWaveAnalyzer fft_4k(4096);
    const auto& pick_fft = [&](double hz) -> const UserWaveAnalyzer& {
        if (hz < 55.0) return fft_16k;
        if (hz < 110.0) return fft_8k;
        return fft_4k;
    };

    // Sharp hand-drawn asymmetric waveform in points form.
    UserWave drawn_pts{};
    drawn_pts.form = UserWaveForm::points;
    for (std::size_t n = 0; n < user_wave_points; ++n) {
        if (n < 64u) drawn_pts.points[n] = static_cast<std::int16_t>(1000 - static_cast<int>(n) * 20);
        else if (n < 128u) drawn_pts.points[n] = -800;
        else drawn_pts.points[n] = static_cast<std::int16_t>(-400 + static_cast<int>(n - 128u) * 10);
    }

    // Rich custom harmonic wave with 128 harmonics and varied phases.
    UserWave rich_harms{};
    rich_harms.form = UserWaveForm::harmonics;
    for (std::size_t k = 1; k <= user_wave_harmonics; ++k) {
        rich_harms.harmonics[k - 1u].amplitude = (k % 3u == 0u ? 0.5 : 1.0) / std::pow(static_cast<double>(k), 0.75);
        rich_harms.harmonics[k - 1u].phase_deg = std::fmod(static_cast<double>(k) * 37.0, 360.0);
    }

    for (const unsigned rate : {44100u, 48000u}) {
        const auto pts_tables = build_user_wave_tables(rate, drawn_pts);
        const auto harm_tables = build_user_wave_tables(rate, rich_harms);
        double worst_pts = -200.0;
        double worst_harm = -200.0;

        for (int note = 21; note <= 115; ++note) {
            const double hz = midi_to_hz(note);
            const auto& fft = pick_fft(hz);
            const std::uint32_t lvl = choose_table_level(hz);
            const std::uint32_t inc = phase_increment(hz, rate);
            std::vector<float> buf(fft.size);

            {
                std::uint32_t ph = 0;
                const auto& tbl = pts_tables->tables.levels[lvl];
                for (auto& s : buf) { s = read_table(tbl, ph); ph += inc; }
                const double db = fft.measure_aliasing_db(buf, hz, rate);
                worst_pts = std::max(worst_pts, db);
                CHECK(db < -78.0);
            }
            {
                std::uint32_t ph = 0;
                const auto& tbl = harm_tables->tables.levels[lvl];
                for (auto& s : buf) { s = read_table(tbl, ph); ph += inc; }
                const double db = fft.measure_aliasing_db(buf, hz, rate);
                worst_harm = std::max(worst_harm, db);
                CHECK(db < -78.0);
            }
        }
        INFO("rate=" << rate << " worst user-wave alias: points=" << worst_pts << " dB, harmonics=" << worst_harm << " dB");
        CHECK(worst_pts < -78.0);
        CHECK(worst_harm < -78.0);
    }
}

TEST_CASE("Wave Synth rejects truncated, out-of-range and mutated user wave opaque states cleanly",
          "[unit][contract][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();

    UserWaveBank mixed{};
    mixed.count = 2;
    mixed.waves[0].form = UserWaveForm::points;
    for (std::size_t n = 0; n < user_wave_points; ++n)
        mixed.waves[0].points[n] = static_cast<std::int16_t>((static_cast<int>(n) % 2 == 0) ? 500 : -500);
    mixed.waves[1] = make_factory_user_wave(2); // harmonics

    const DeviceBlob valid_blob = encode_user_waves(mixed);
    const auto valid_bytes = valid_blob.view();
    REQUIRE(valid_bytes.size() == 6u + (1u + 512u) + (1u + 2048u));

    const auto check_rejected = [&](std::vector<std::uint8_t> raw) {
        auto state = catalog.defaults(provider.id);
        state.opaque = DeviceBlob(std::move(raw));
        CHECK_THROWS_AS(catalog.effective(state), Error);
    };

    // Every non-empty prefix truncation must be rejected cleanly.
    for (std::size_t len = 1; len < valid_bytes.size(); ++len) {
        check_rejected(std::vector<std::uint8_t>(valid_bytes.begin(), valid_bytes.begin() + static_cast<std::ptrdiff_t>(len)));
    }

    // Trailing byte must be rejected.
    {
        std::vector<std::uint8_t> extra(valid_bytes.begin(), valid_bytes.end());
        extra.push_back(0);
        check_rejected(std::move(extra));
    }

    // Header faults: bad magic, bad version, count 0, count 9, bad form byte.
    for (const std::size_t pos : {std::size_t{0}, std::size_t{3}}) {
        std::vector<std::uint8_t> bad(valid_bytes.begin(), valid_bytes.end());
        bad[pos] ^= 0xffu;
        check_rejected(std::move(bad));
    }
    for (const std::uint8_t bad_ver : {std::uint8_t{0}, std::uint8_t{2}, std::uint8_t{255}}) {
        std::vector<std::uint8_t> bad(valid_bytes.begin(), valid_bytes.end());
        bad[4] = bad_ver;
        check_rejected(std::move(bad));
    }
    for (const std::uint8_t bad_cnt : {std::uint8_t{0}, std::uint8_t{9}, std::uint8_t{255}}) {
        std::vector<std::uint8_t> bad(valid_bytes.begin(), valid_bytes.end());
        bad[5] = bad_cnt;
        check_rejected(std::move(bad));
    }
    {
        std::vector<std::uint8_t> bad(valid_bytes.begin(), valid_bytes.end());
        bad[6] = 2u; // invalid form
        check_rejected(std::move(bad));
    }

    // Out-of-range point (-1001, 1001, -32768).
    for (const std::int16_t bad_pt : {std::int16_t{-1001}, std::int16_t{1001}, std::int16_t{-32768}}) {
        std::vector<std::uint8_t> bad(valid_bytes.begin(), valid_bytes.end());
        const auto u = static_cast<std::uint16_t>(bad_pt);
        bad[7] = static_cast<std::uint8_t>(u & 0xffu);
        bad[8] = static_cast<std::uint8_t>((u >> 8u) & 0xffu);
        check_rejected(std::move(bad));
    }

    // Out-of-range / non-finite harmonic amplitude & phase.
    const std::size_t harm_start = 6u + 1u + 512u + 1u;
    const auto set_f64 = [](std::vector<std::uint8_t>& buf, std::size_t off, double v) {
        const std::uint64_t bits = std::bit_cast<std::uint64_t>(v);
        for (unsigned i = 0; i < 8u; ++i)
            buf[off + i] = static_cast<std::uint8_t>((bits >> (i * 8u)) & 0xffu);
    };
    for (const double bad_amp : {-0.001, 1.001, std::numeric_limits<double>::quiet_NaN(),
                                 std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()}) {
        std::vector<std::uint8_t> bad(valid_bytes.begin(), valid_bytes.end());
        set_f64(bad, harm_start, bad_amp);
        check_rejected(std::move(bad));
    }
    for (const double bad_ph : {-0.001, 360.001, std::numeric_limits<double>::quiet_NaN(),
                                std::numeric_limits<double>::infinity()}) {
        std::vector<std::uint8_t> bad(valid_bytes.begin(), valid_bytes.end());
        set_f64(bad, harm_start + 8u, bad_ph);
        check_rejected(std::move(bad));
    }

    // Deterministic fuzz: 500 mutated blobs must either reject cleanly or build valid finite tables without UB.
    std::mt19937 rng(0x57415645u);
    for (int trial = 0; trial < 500; ++trial) {
        std::vector<std::uint8_t> mutated(valid_bytes.begin(), valid_bytes.end());
        const unsigned op = rng() % 4u;
        if (op == 0u) {
            mutated.resize(rng() % mutated.size());
        } else if (op == 1u) {
            mutated.push_back(static_cast<std::uint8_t>(rng() & 0xffu));
        } else {
            const std::size_t flips = 1u + (rng() % 6u);
            for (std::size_t f = 0; f < flips; ++f) {
                const std::size_t idx = rng() % mutated.size();
                mutated[idx] ^= static_cast<std::uint8_t>(1u << (rng() % 8u));
            }
        }
        try {
            const auto decoded = decode_user_waves(DeviceBlob(mutated));
            REQUIRE(decoded.count >= 1u);
            REQUIRE(decoded.count <= max_user_waves);
            const auto built = build_user_wave_tables(48000, decoded.waves[0]);
            CHECK(std::ranges::all_of(built->storage, [](float s) { return std::isfinite(s); }));
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::invalid);
        }
    }
}

} // namespace
