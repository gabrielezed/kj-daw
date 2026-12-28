// ADR-116 (#249): the kind, root, key and tempo of a sound, each with the chance that it is right.
#include <kj/sound_tags.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <random>
#include <vector>

namespace {
using namespace kj;
constexpr unsigned rate = 22'050;

std::vector<float> silence(double seconds) { return std::vector<float>(static_cast<std::size_t>(std::llround(seconds * rate))); }

// A decaying tone whose pitch falls from `start` to `end` Hz.
void strike(std::vector<float>& audio, double at, double seconds, double start, double end, double level = 0.7) {
    const auto first = static_cast<std::size_t>(at * rate);
    double phase = 0;
    for (std::size_t i = first; i < audio.size() && static_cast<double>(i - first) < seconds * rate; ++i) {
        const auto t = static_cast<double>(i - first) / rate;
        phase += 2 * std::numbers::pi * (end + (start - end) * std::exp(-t * 40)) / rate;
        audio[i] += static_cast<float>(level * std::sin(phase) * std::exp(-3 * t / seconds) * std::min(1.0, t * 500));
    }
}
void hiss(std::vector<float>& audio, double at, double seconds, double level) {
    std::mt19937 random(7);
    std::uniform_real_distribution<double> noise(-level, level);
    const auto first = static_cast<std::size_t>(at * rate);
    for (std::size_t i = first; i < audio.size() && static_cast<double>(i - first) < seconds * rate; ++i)
        audio[i] += static_cast<float>(noise(random) * std::exp(-4 * static_cast<double>(i - first) / rate / seconds));
}
SoundTags tags(const std::vector<float>& audio, std::string_view name = {}) {
    return tag_sound({audio, rate, 1, {0, audio.size()}}, name, sample_tempo_hints(name, {}));
}

std::vector<float> beat(double bpm, double beats) {
    auto audio = silence(beats * 60 / bpm);
    for (int step = 0; step < 2 * beats; ++step) {
        const auto at = step * 30 / bpm;
        if (step % 4 == 0) strike(audio, at, 0.2, 180, 50);
        if (step % 4 == 2) hiss(audio, at, 0.15, 0.5);
        hiss(audio, at, 0.03, 0.2);
    }
    return audio;
}
} // namespace

TEST_CASE("A tuned kick is a one-shot with a root, and noise has neither root nor key", "[unit][signal]") {
    auto kick = silence(0.9);
    strike(kick, 0, 0.9, 220, 55);
    const auto tuned = tags(kick);
    REQUIRE(tuned.kind);
    CHECK(tuned.kind->value == SoundKind::one_shot);
    CHECK(tuned.kind->origin == TagOrigin::detected);
    REQUIRE(tuned.root);
    CHECK(tuned.root->value.note == 33);
    CHECK(std::abs(tuned.root->value.cents) < 20);
    CHECK_FALSE(tuned.key);
    CHECK_FALSE(tuned.tempo);

    auto noise = silence(0.8);
    hiss(noise, 0, 0.8, 0.5);
    const auto plain = tags(noise);
    CHECK((!plain.kind || plain.kind->value == SoundKind::one_shot));
    CHECK_FALSE(plain.root);
    CHECK_FALSE(plain.key);

    CHECK(tags(silence(1)) == SoundTags{});
}

TEST_CASE("Whole bars are a loop with its tempo and beats, and other lengths are not", "[unit][signal]") {
    const auto loop = tags(beat(120, 8));
    REQUIRE(loop.kind);
    CHECK(loop.kind->value == SoundKind::loop);
    REQUIRE(loop.tempo);
    CHECK(loop.tempo->value == SoundTempo{120'000, 8});
    CHECK(loop.tempo->confidence == 95);
    CHECK_FALSE(loop.root);
    const auto cut = tags(beat(120, 9.6));
    REQUIRE(cut.kind);
    CHECK(cut.kind->value == SoundKind::phrase);
}

TEST_CASE("A name can say the kind, the key and the tempo", "[unit][signal]") {
    const auto audio = beat(80, 8);
    const auto named = tags(audio, "Loops/Dusty_80bpm_F#min");
    REQUIRE(named.kind);
    CHECK(named.kind->value == SoundKind::loop);
    CHECK(named.kind->origin == TagOrigin::name);
    REQUIRE(named.key);
    CHECK(named.key->value.key == MusicalKey{6, SampleScale::minor});
    CHECK(named.key->origin == TagOrigin::name);
    REQUIRE(named.tempo);
    CHECK(named.tempo->value.milli_bpm == 80'000);
    CHECK(tags(audio, "Loops/Snare One Shot").kind->value == SoundKind::one_shot); // The file, not its folder
    CHECK(tags(audio, "Take in Bb major").key->value.key == MusicalKey{10, SampleScale::major});
    for (const auto* name : {"A Beat", "Drum D", "Bm-tss, Am I", "am", "E maker"}) {
        const auto key = tags(audio, name).key;
        CHECK((!key || key->origin == TagOrigin::detected || std::string_view(name).starts_with("Bm")));
    }
}

TEST_CASE("Keys are read as musicians write them", "[unit][signal]") {
    CHECK(parse_musical_key("Am") == MusicalKey{9, SampleScale::minor});
    CHECK(parse_musical_key("C") == MusicalKey{0, SampleScale::major});
    CHECK(parse_musical_key("Ebmaj") == MusicalKey{3, SampleScale::major});
    CHECK(parse_musical_key("G# minor") == MusicalKey{8, SampleScale::minor});
    CHECK(parse_musical_key("Cb") == MusicalKey{11, SampleScale::major});
    for (const auto* text : {"", "H", "am", "Amx", "C  major", "A minor "}) CHECK_FALSE(parse_musical_key(text));
}
