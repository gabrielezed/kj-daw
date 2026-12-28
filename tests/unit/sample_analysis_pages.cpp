#include <kj/asset_media.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/sample_analysis.hpp>

#include "../test_devices.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace kj;

// Minimal JSON field extraction for flat test verification without pulling a parser dependency into tests.
std::optional<std::uint64_t> uint_after(std::string_view text, std::string_view key, std::size_t from = 0) {
    const auto pos = text.find(key, from);
    if (pos == std::string_view::npos) return std::nullopt;
    auto at = pos + key.size();
    if (at >= text.size() || text[at] < '0' || text[at] > '9') return std::nullopt;
    std::uint64_t value = 0;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9') value = value * 10 + static_cast<std::uint64_t>(text[at++] - '0');
    return value;
}

std::vector<std::uint64_t> cut_frames(std::string_view json) {
    const auto cuts = json.find("\"cuts\":{");
    REQUIRE(cuts != std::string_view::npos);
    const auto items = json.find("\"items\":[", cuts);
    REQUIRE(items != std::string_view::npos);
    const auto end = json.find(']', items);
    REQUIRE(end != std::string_view::npos);
    const auto slice = json.substr(items, end - items);
    std::vector<std::uint64_t> frames;
    for (std::size_t at = 0;;) {
        const auto next = slice.find("\"frame\":", at);
        if (next == std::string_view::npos) break;
        const auto frame = uint_after(slice, "\"frame\":", next);
        REQUIRE(frame.has_value());
        frames.push_back(*frame);
        at = next + 8;
    }
    return frames;
}

// Single-voice alternating notes with periodic phrase pauses: exercises both note cuts and phrase cuts.
std::vector<float> pitched_notes(std::size_t count, double note_seconds, unsigned rate) {
    constexpr std::array<int, 4> pitches{60, 67, 64, 69};
    constexpr std::size_t per_phrase = 50;
    constexpr double pause_seconds = 0.20;
    const auto phrases = (count + per_phrase - 1) / per_phrase;
    const auto total_seconds = 0.1 + static_cast<double>(count) * note_seconds + static_cast<double>(phrases) * pause_seconds + 0.2;
    std::vector<float> audio(static_cast<std::size_t>(std::ceil(total_seconds * rate)));
    double at = 0.1;
    for (std::size_t i = 0; i < count; ++i) {
        if (i > 0 && i % per_phrase == 0) at += pause_seconds;
        const auto hz = 440.0 * std::exp2((pitches[i % pitches.size()] - 69) / 12.0);
        const auto first = static_cast<std::size_t>(at * rate);
        const auto length = static_cast<std::size_t>(note_seconds * rate);
        double phase = 0;
        for (std::size_t s = 0; s < length && first + s < audio.size(); ++s) {
            const auto t = static_cast<double>(s) / rate;
            phase += 2 * std::numbers::pi * hz / rate;
            double sum = 0;
            for (int h = 1; h <= 4 && h * hz < rate * 0.45; ++h) sum += std::sin(h * phase) / h;
            const auto env = std::min({1.0, t / 0.004, (note_seconds - t) / 0.006});
            audio[first + s] += static_cast<float>(0.3 * env * sum);
        }
        at += note_seconds;
    }
    return audio;
}

// Alternating strong (beats 1, 3) and softer (beats 2, 4) hits at 125 BPM: the 2-beat lag (62.5 BPM) correlates more
// strongly with itself than the 1-beat lag (125 BPM), so 62.5 BPM has higher confidence while 125 BPM ranks first by score.
std::vector<float> alternating_beat_loop(double bpm, unsigned beats, unsigned rate) {
    const auto beat = 60.0 / bpm;
    std::vector<float> audio(static_cast<std::size_t>(std::llround(beats * beat * rate)));
    std::mt19937 random(7);
    std::uniform_real_distribution<double> noise(-1.0, 1.0);
    for (unsigned b = 0; b < beats; ++b) {
        const auto first = static_cast<std::size_t>(b * beat * rate);
        const bool heavy = b % 2 == 0;
        for (std::size_t i = 0; i < rate / 8 && first + i < audio.size(); ++i) {
            const auto t = static_cast<double>(i) / rate;
            if (heavy)
                audio[first + i] += static_cast<float>(0.5 * noise(random) * std::exp(-35.0 * t) +
                                                       0.6 * std::sin(2 * std::numbers::pi * 65.0 * t) * std::exp(-18.0 * t));
            else
                audio[first + i] += static_cast<float>(0.06 * std::sin(2 * std::numbers::pi * 1'200.0 * t) * std::exp(-60.0 * t));
        }
    }
    return audio;
}

} // namespace

TEST_CASE("Paged cuts reach every cut past 1024 once in order and report truncated coverage", "[audio][sample-analysis]") {
    constexpr unsigned rate = 8'000;
    // 1,100 alternating 80 ms notes across 22 phrases (~93 s): exceeds sample_analysis_max_cuts (1,024).
    const auto audio = pitched_notes(1'100, 0.08, rate);
    const auto result = analyze_sample({audio, rate, 1, {0, audio.size()}});
    REQUIRE(result.cuts.total > sample_analysis_max_cuts);
    REQUIRE(result.cuts.cuts.size() == result.cuts.total);
    CHECK(std::ranges::is_sorted(result.cuts.cuts, {}, &SampleCut::frame));

    // Unpaged output caps at sample_analysis_max_cuts and states which part of the recording the kept ones cover.
    std::ostringstream unpaged;
    write_sample_analysis(unpaged, result);
    const auto unpaged_text = unpaged.str();
    const auto cuts_pos = unpaged_text.find("\"cuts\":{");
    REQUIRE(cuts_pos != std::string::npos);
    CHECK(unpaged_text.find("\"total\":" + std::to_string(result.cuts.total) + ",\"truncated\":true,\"offset\":0,\"nextOffset\":" +
                            std::to_string(sample_analysis_max_cuts) + ",\"coveredEndFrame\":" +
                            std::to_string(result.cuts.cuts[sample_analysis_max_cuts - 1].frame) + ",\"items\":[",
                            cuts_pos) != std::string::npos);
    CHECK(cut_frames(unpaged_text).size() == sample_analysis_max_cuts);

    // Summary-only output keeps cuts.items empty with the real total (existing contract unchanged).
    std::ostringstream summary_only;
    write_sample_analysis(summary_only, result, SamplePage{0, sample_phrase_page});
    CHECK(summary_only.str().find("\"cuts\":{\"total\":" + std::to_string(result.cuts.total) + ",\"truncated\":false,\"items\":[]}") !=
          std::string::npos);

    // Reading every cut page yields every cut once, in strictly increasing frame order, past 1,024.
    std::vector<std::uint64_t> paged_frames;
    std::size_t offset = 0;
    std::size_t pages = 0;
    for (;;) {
        std::ostringstream out;
        write_sample_analysis(out, result, std::nullopt, SamplePage{offset, sample_cut_page});
        const auto text = out.str();
        const auto cpos = text.find("\"cuts\":{");
        REQUIRE(cpos != std::string::npos);
        CHECK(text.find("\"segments\":[]") != std::string::npos);
        CHECK(text.find("\"phrases\":[]") != std::string::npos);
        CHECK(text.find("\"truncated\":false", cpos) != std::string::npos);
        CHECK(uint_after(text, "\"offset\":", cpos) == offset);
        const auto page_frames = cut_frames(text);
        paged_frames.insert(paged_frames.end(), page_frames.begin(), page_frames.end());
        ++pages;
        const auto next_key = text.find("\"nextOffset\":", cpos);
        REQUIRE(next_key != std::string::npos);
        if (text.compare(next_key + 13, 4, "null") == 0) break;
        const auto next = uint_after(text, "\"nextOffset\":", cpos);
        REQUIRE(next.has_value());
        REQUIRE(*next > offset);
        offset = static_cast<std::size_t>(*next);
        REQUIRE(pages < 32);
    }
    REQUIRE(pages > 4);
    REQUIRE(paged_frames.size() == result.cuts.total);
    for (std::size_t i = 0; i < paged_frames.size(); ++i) {
        CHECK(paged_frames[i] == result.cuts.cuts[i].frame);
        if (i > 0) CHECK(paged_frames[i] > paged_frames[i - 1]);
    }
}

TEST_CASE("Tempo candidate score agrees with order even when confidence disagrees", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    const auto audio = alternating_beat_loop(125.0, 32, rate);
    const auto result = analyze_sample({audio, rate, 1, {0, audio.size()}});
    REQUIRE(result.tempos.size() >= 2);
    for (std::size_t i = 0; i < result.tempos.size(); ++i)
        INFO("candidate " << i << ": bpm=" << result.tempos[i].bpm << " confidence=" << result.tempos[i].confidence
                          << " score=" << result.tempos[i].score);

    bool found_disagreement = false;
    for (std::size_t i = 0; i + 1 < result.tempos.size(); ++i) {
        CHECK(result.tempos[i].score >= result.tempos[i + 1].score);
        if (result.tempos[i].confidence < result.tempos[i + 1].confidence) {
            found_disagreement = true;
            CHECK(result.tempos[i].score > result.tempos[i + 1].score);
        }
    }
    CHECK(found_disagreement);

    std::ostringstream json;
    write_sample_analysis(json, result);
    const auto text = json.str();
    const auto tempo_pos = text.find("\"tempo\":{");
    REQUIRE(tempo_pos != std::string::npos);
    CHECK(text.find("\"score\":", tempo_pos) != std::string::npos);
    CHECK(text.find("\"confidence\":", tempo_pos) != std::string::npos);
}

TEST_CASE("Asset analysis job accepts a cuts page alongside or without summary", "[audio][sample-analysis]") {
    constexpr unsigned rate = 8'000;
    const auto audio = pitched_notes(20, 0.12, rate);
    const auto content = AssetMedia::create(rate, 1, audio);
    Project project{"Cuts", 120'000, 3, {}};
    project.assets.push_back({{1}, "Hits", content->metadata(), content});
    AudioJobs jobs(kj::test::devices());
    jobs.submit_sample("owner", "paged", project, {"session", 1, {1}}, std::nullopt, SamplePage{0, 4}, SamplePage{2, 5});
    auto job = jobs.status("owner", "paged", AudioJobKind::analysis);
    for (const auto deadline = AudioJobs::Clock::now() + std::chrono::seconds(20);
         (job.state == AudioJobState::queued || job.state == AudioJobState::running) && AudioJobs::Clock::now() < deadline;
         job = jobs.status("owner", "paged", AudioJobKind::analysis))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(job.state == AudioJobState::completed);
    REQUIRE(job.listening);
    CHECK(job.listening->find("\"summary\":{") != std::string::npos);
    const auto cpos = job.listening->find("\"cuts\":{");
    REQUIRE(cpos != std::string::npos);
    CHECK(uint_after(*job.listening, "\"offset\":", cpos) == 2);
    CHECK(uint_after(*job.listening, "\"nextOffset\":", cpos) == 7);
    CHECK(cut_frames(*job.listening).size() == 5);
}
