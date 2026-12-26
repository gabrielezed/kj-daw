// #222, #223 and #228: placing, copying and repeating audio items, instruments made from them, and short replies.
#include "../test_devices.hpp"

#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/item_instrument.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/queries.hpp>
#include <kj/session.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <numbers>
#include <random>
#include <sstream>

namespace {
using namespace kj;
constexpr std::uint32_t rate = 48'000; // 120 BPM: 960 ticks are 24,000 frames.

std::shared_ptr<const AudioAssetContent> recording(const std::vector<std::int16_t>& levels) {
    std::string bytes = "RIFF....WAVEfmt ";
    const auto word = [&](std::uint32_t value, int size) { for (int i = 0; i < size; ++i) bytes += static_cast<char>(value >> (8 * i)); };
    word(16, 4), word(1, 2), word(1, 2), word(rate, 4), word(rate * 2, 4), word(2, 2), word(16, 2);
    bytes += "data";
    word(static_cast<std::uint32_t>(levels.size() * 2), 4);
    for (const auto level : levels) word(static_cast<std::uint16_t>(level), 2);
    const auto size = static_cast<std::uint32_t>(bytes.size() - 8);
    for (int i = 0; i < 4; ++i) bytes[static_cast<std::size_t>(4 + i)] = static_cast<char>(size >> (8 * i));
    const auto path = std::filesystem::current_path() / ("placement-" + std::to_string(std::random_device{}()) + ".wav");
    std::ofstream(path, std::ios::binary) << bytes;
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return content;
}

std::vector<std::int16_t> tone(double frequency, std::size_t frames = 2 * rate) {
    std::vector<std::int16_t> result(frames);
    for (std::size_t i = 0; i < frames; ++i)
        result[i] = static_cast<std::int16_t>(12'000 * std::sin(2 * std::numbers::pi * frequency * static_cast<double>(i) / rate));
    return result;
}

struct Work {
    Session session{Project{"Placement", 120'000, 1, {}}, test::devices()};
    Snapshot state = session.snapshot();
    explicit Work(const std::vector<std::int16_t>& levels = tone(220)) {
        state = session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Loop", recording(levels)}, AddTrack{"Chops"}}).state;
    }
    EditResult run(const std::string& records) {
        const auto batch = read_named_batch("KJ-EDIT 1\n" + records + "\n",
                                            [&](std::span<const Command> commands) { return session.preview(state.revision, commands); });
        auto result = session.commit(state.revision, batch.commands);
        state = result.state;
        return result;
    }
    const std::vector<AudioRegion>& items() const { return state.project->tracks[0].regions; }
    const AudioRegion& last() const { return items().back(); }
    std::string track() const { return std::to_string(state.project->tracks[0].id.value); }
};

std::string word(std::uint64_t id) { return std::to_string(id); }
std::string json(const Value& value) {
    std::ostringstream out;
    write_client_json(out, value);
    return out.str();
}
} // namespace

TEST_CASE("ITEM-001 one operation places a chop with everything about it", "[unit][items]") {
    Work work;
    const auto before = work.state.revision;
    // track asset at offset frames snap stretch pitch fade-in fade-out gain reversed
    work.run("audio-regions.place " + work.track() + " 1 1920 1000 24000 6000 1000000 700 240 480 -300 0");
    CHECK(work.state.revision == before + 1);
    const auto item = work.last();
    CHECK(item.offset == 1000);
    CHECK(item.frames == 24'000);
    CHECK(item.pitch == 700);
    CHECK(item.fade_in == 240);
    CHECK(item.fade_out == 480);
    CHECK(item.gain == -300);
    CHECK(item.snap == 6000);
    CHECK(item.start.value == 1920 - 240); // The accent, not the start, is on the beat.
    CHECK(region_anchor(*work.state.project, item).value == 1920);
    work.state = work.session.undo(work.state.revision);
    CHECK(work.items().empty());

    SECTION("the optional fields can be left out") {
        work.run("audio-regions.place " + work.track() + " 1 960 0 24000");
        auto plain = work.last();
        work.run("audio-regions.add " + work.track() + " 1 960 0 24000");
        plain.id = work.last().id;
        CHECK(work.last() == plain);
    }
    SECTION("nothing changes when one part is wrong") {
        const auto revision = work.state.revision;
        CHECK_THROWS_AS(work.run("audio-regions.place " + work.track() + " 1 960 0 24000 24000"), Error);           // Snap outside.
        CHECK_THROWS_AS(work.run("audio-regions.place " + work.track() + " 1 0 0 24000 6000"), Error);              // Starts before the song.
        CHECK_THROWS_AS(work.run("audio-regions.place " + work.track() + " 1 960 0 24000 0 1000000 9000"), Error); // Pitch.
        CHECK(work.session.snapshot().revision == revision);
    }
}

TEST_CASE("ITEM-001 the accent stays on the beat after every edit", "[unit][items]") {
    Work work;
    work.run("audio-regions.place " + work.track() + " 1 1920 0 24000 6000");
    const auto id = work.last().id;
    const auto text = word(id.value);
    const auto accent = [&](const AudioRegion& item) { return region_anchor(*work.state.project, item).value; };
    const auto item = [&] { return *find_region(*work.state.project, id); };

    work.run("audio-regions.align " + text + " " + work.track() + " 3840");
    CHECK(accent(item()) == 3840);
    work.run("audio-regions.set-time-pitch " + text + " 1500000 0");
    CHECK(accent(item()) == 3840);
    CHECK(item().start.value == 3840 - 360);
    work.run("audio-regions.duplicate " + text + " " + work.track() + " 5760");
    CHECK(accent(work.last()) == 5760);
    auto copy = work.last();
    copy.id = item().id, copy.start = item().start;
    CHECK(copy == item()); // Every property came along.

    SECTION("edges and halves keep it on the same sound") {
        work.run("audio-regions.trim " + text + " " + word(static_cast<std::uint64_t>(item().start.value + 120)) + " 2000 22000");
        CHECK(item().snap == 4000);
        CHECK(accent(item()) == 3840);
        work.run("audio-regions.split " + text + " 3700");
        CHECK(item().snap == 0);
        CHECK(accent(work.last()) == 3840);
    }
    SECTION("reversing keeps it on the same sound") {
        work.run("audio-regions.set-properties " + text + " 0 0 1 0");
        CHECK(item().snap == 24'000 - 1 - 6000);
        work.run("audio-regions.set-properties " + text + " 0 0 0 0");
        CHECK(item().snap == 6000);
    }
    SECTION("tempo changes do not move it") {
        work.run("tempo.add-point 5000 90000");
        work.run("audio-regions.align " + text + " " + work.track() + " 7680");
        CHECK(std::abs(accent(item()) - 7680) <= 1);
    }
}

TEST_CASE("ITEM-001 eight repeats a sixteenth apart rise by a semitone in one step", "[unit][items]") {
    Work work;
    work.run("audio-regions.place " + work.track() + " 1 960 0 6000 1500 1000000 0 100 200 -600");
    const auto id = work.last().id;
    const auto before = work.state;
    const auto result = work.run("audio-regions.add-repeats " + word(id.value) + " 8 240 100 -50");
    CHECK(result.created.size() == 8);
    REQUIRE(work.items().size() == 9);
    for (std::int64_t i = 1; i <= 8; ++i) {
        const auto& copy = work.items()[static_cast<std::size_t>(i)];
        CHECK(region_anchor(*work.state.project, copy).value == 960 + i * 240);
        CHECK(copy.pitch == i * 100);
        CHECK(copy.gain == -600 - i * 50);
        CHECK(copy.fade_out == 200);
    }
    work.state = work.session.undo(work.state.revision);
    CHECK(work.items() == before.project->tracks[0].regions);
    CHECK_THROWS_AS(work.run("audio-regions.add-repeats " + word(id.value) + " 25 240 100"), Error); // The last one would pass 24 semitones.
    CHECK_THROWS_AS(work.run("audio-regions.add-repeats " + word(id.value) + " 4 0"), Error);
}

TEST_CASE("ITEM-001 the snap point is stored, compared and read by older files", "[contract][persistence][items]") {
    Work work;
    work.run("audio-regions.place " + work.track() + " 1 960 0 24000 6000");
    const auto id = work.last().id;
    std::stringstream file;
    write_project(file, *work.state.project);
    const auto text = file.str();
    CHECK(text.starts_with("KJ-PROJECT 30\n"));
    CHECK(read_project(file).tracks[0].regions == work.items());
    // Format 29 has no such field, and refuses one.
    auto newer = text;
    newer.replace(0, 13, "KJ-PROJECT 29");
    std::istringstream refused(newer);
    CHECK_THROWS_AS(read_project(refused), Error);
    work.run("audio-regions.set-snap " + word(id.value) + " 0");
    std::ostringstream plain;
    write_project(plain, *work.state.project);
    auto older = plain.str();
    older.replace(0, 13, "KJ-PROJECT 29");
    std::istringstream before(older);
    CHECK(read_project(before) == *work.state.project);
    CHECK(json(read_project("routing", *work.state.project, test::devices())).find("\"snapFrames\":\"0\"") != std::string::npos);
}

TEST_CASE("ITEM-002 a sampler track plays exactly the selected frames", "[unit][audio][sampler]") {
    std::vector<std::int16_t> ramp(20'000);
    for (std::size_t i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<std::int16_t>(i + 1);
    Work work(ramp);
    work.run("audio-regions.place " + work.track() + " 1 0 1000 16000 0 1000000 0 0 0 -600");
    const auto id = word(work.last().id.value);
    const auto assets = work.state.project->assets.size();
    const auto before = work.state;
    work.run("tracks.add-from-item " + id + " \"kj.sampler\" 3000 5000");
    REQUIRE(work.state.project->tracks.size() == 2);
    CHECK(work.state.project->assets.size() == assets); // The same recording.
    const auto& state = work.state.project->tracks[1].instrument;
    REQUIRE(state.audio_bindings.size() == 1);
    CHECK(state.audio_bindings[0].asset.value == 1);

    const auto* provider = test::devices().find("kj.sampler");
    const auto& content = *work.state.project->assets[0].content;
    const std::array audio{ResolvedAudioAsset{"sample", rate, 1, content.samples(), work.state.project->assets[0].content}};
    auto settings = test::devices().effective(state);
    for (auto& parameter : settings.parameters) {
        if (parameter.id == "level") CHECK(std::get<double>(parameter.value) == Catch::Approx(-6));
        if (parameter.id == "level") parameter.value = 0.0;
    }
    const auto root = 60u;
    const auto note = provider->prepare_with_audio(settings, rate, audio).note({rate, root, 127, rate});
    CHECK(note.frames == 5000);
    std::vector<float> heard(5000);
    note.add(0, heard);
    // Away from the envelope's first and last moments, each frame is the frame of the recording.
    for (std::size_t i = 1000; i < 4000; i += 100) CHECK(heard[i] == Catch::Approx(content.samples()[3000 + i]).epsilon(0.001));

    work.state = work.session.undo(work.state.revision);
    CHECK(work.state.project->tracks == before.project->tracks); // One step.
    CHECK_THROWS_AS(work.run("tracks.add-from-item " + id + " \"kj.sampler\" 500 5000"), Error); // Outside the item.
    CHECK_THROWS_AS(work.run("tracks.add-from-item " + id + " \"kj.poly-synth\""), Error);       // Declares no such ability.
}

TEST_CASE("ITEM-002 the item's pitch and gain carry over, and the rest is named", "[unit][audio][sampler]") {
    Work work(tone(220)); // A3 is MIDI note 57.
    work.run("audio-regions.place " + work.track() + " 1 0 0 48000 0 1000000 250");
    const auto id = work.last().id;
    const auto plan = plan_item_instrument(*work.state.project, test::devices(), {id, "kj.sampler"});
    REQUIRE(plan.instrument.root);
    CHECK(std::abs(*plan.instrument.root - 59.5) <= 0.5); // 250 cents above 57.
    CHECK(std::ranges::any_of(plan.instrument.left_out, [](const auto& left) { return left.what == "stretch"; }));
    const auto value = json(item_instrument_value(*work.state.project, test::devices(), {id, "kj.sampler"}));
    CHECK(value.find("\"leftOut\":[{\"what\":\"stretch\"") != std::string::npos);
    CHECK(value.find("\"root\":") != std::string::npos);

    std::mt19937 random(7);
    std::vector<std::int16_t> noise(rate);
    for (auto& level : noise) level = static_cast<std::int16_t>(static_cast<int>(random() % 20'000) - 10'000);
    Work unpitched(noise);
    unpitched.run("audio-regions.place " + unpitched.track() + " 1 0 0 48000");
    const auto other = plan_item_instrument(*unpitched.state.project, test::devices(), {unpitched.last().id, "kj.sampler"});
    CHECK_FALSE(other.instrument.root);
    CHECK(std::ranges::any_of(other.instrument.left_out, [](const auto& left) { return left.what == "root note"; }));

    // Any provider can offer this. Discovery says which do.
    std::ostringstream out;
    write_device_description(out, test::devices(), "kj.sampler", 0, 1);
    CHECK(out.str().find("\"fromAudioItem\":{") != std::string::npos);
}

TEST_CASE("ITEM-002 each hit gets its own key", "[unit][audio][sampler]") {
    std::vector<std::int16_t> hits(2 * rate);
    for (std::size_t hit = 0; hit < 4; ++hit)
        for (std::size_t i = 0; i < 6000; ++i)
            hits[hit * 24'000 + i] = static_cast<std::int16_t>(20'000 * std::exp(-static_cast<double>(i) / 1200) *
                                                               std::sin(2 * std::numbers::pi * 300 * static_cast<double>(i) / rate));
    Work work(hits);
    work.run("audio-regions.place " + work.track() + " 1 0 0 96000");
    work.run("tracks.add-from-item " + word(work.last().id.value) + " \"kj.sampler\" 0 0 1");
    const auto* provider = test::devices().find("kj.sampler");
    const auto cuts = provider->divisions->read(work.state.project->tracks[1].instrument);
    CHECK(cuts.size() == 3); // Three cuts between four hits.
}

TEST_CASE("API-011 one short reply finds an effect among fifteen tracks", "[contract][api]") {
    Work work;
    std::string batch;
    for (int i = 0; i < 14; ++i) batch += "$t" + word(static_cast<std::uint64_t>(i)) + " = tracks.add \"Track " + word(static_cast<std::uint64_t>(i)) + "\"\n";
    for (int i = 0; i < 14; ++i)
        for (const auto* type : {"kj.eq", i == 9 ? "kj.compressor" : "kj.delay"}) batch += "inserts.add $t" + word(static_cast<std::uint64_t>(i)) + " \"" + type + "\" 0\n";
    batch.pop_back();
    work.run(batch);
    const auto& project = *work.state.project;
    const auto query = [&](ValueMap fields) { return json(read_project("inserts", project, test::devices(), fields)); };
    const auto everything = query({});
    INFO(everything.size());
    const auto found = query({{"filter", {std::string("COMPRESSOR")}}});
    CHECK(found.size() < 4000);
    CHECK(found.find("\"type\":\"kj.compressor\"") != std::string::npos);
    CHECK(found.find("\"channelName\":\"Track 9\"") != std::string::npos);
    CHECK(found.find("kj.delay") == std::string::npos);
    CHECK(found.find("parameters") == std::string::npos);
    const auto one = query({{"channel", {project.tracks[1].id.value}}});
    CHECK(one.size() < 600);
    CHECK_THROWS_AS(query({{"channel", {std::uint64_t{999'999}}}}), Error);
    // Only what differs from the defaults of the instrument.
    const auto instruments = json(read_project("instruments", project, test::devices()));
    CHECK(instruments.find("\"parameters\":{}") != std::string::npos);
}

TEST_CASE("API-011 four hundred notes in nineteen sources give a short receipt", "[contract][api]") {
    Work work;
    std::string batch;
    for (int source = 0; source < 19; ++source) {
        batch += "$s" + word(static_cast<std::uint64_t>(source)) + " = sources.add \"Phrase\" 15360\nsources.add-notes $s" + word(static_cast<std::uint64_t>(source)) + " ";
        for (int note = 0; note < 22; ++note) batch += (note ? ";" : "") + word(static_cast<std::uint64_t>(note * 480)) + ",240,60,100";
        batch += '\n';
    }
    batch.pop_back();
    const auto named = read_named_batch("KJ-EDIT 1\n" + batch + "\n",
                                        [&](std::span<const Command> commands) { return work.session.preview(work.state.revision, commands); });
    const auto base = work.state.revision;
    const auto result = work.session.commit(base, named.commands);
    std::ostringstream brief, full;
    write_short_receipt(brief, base, result, false, &named.names);
    write_edit_receipt(full, base, result, false, &named.names);
    INFO(brief.str());
    CHECK(brief.str().size() < 2000);
    CHECK(brief.str().find("\"noteCount\":418") != std::string::npos);
    CHECK(brief.str().find("\"$s18\"") != std::string::npos);
    CHECK(full.str().size() > brief.str().size());
}
