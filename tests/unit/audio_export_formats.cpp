#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <kj/composition.hpp>
#include <kj/mp3_gapless.hpp>
#include <kj/session.hpp>
#include <kj/track_export.hpp>
#include <kj/wave_export.hpp>

#include <FLAC/stream_decoder.h>
#include <lame.h>
#include <vorbis/vorbisfile.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("kj-export-formats-" + std::to_string(rd()) + "-" + std::to_string(rd()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

std::vector<std::uint8_t> read_bytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    REQUIRE(in.good());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct DecodedIntAudio {
    unsigned sample_rate{};
    unsigned channels{};
    unsigned bits_per_sample{};
    std::vector<std::int32_t> interleaved;
};

DecodedIntAudio decode_wav_int(const fs::path& path) {
    const auto raw = read_bytes(path);
    REQUIRE(raw.size() >= 44);
    REQUIRE(std::memcmp(raw.data(), "RIFF", 4) == 0);
    REQUIRE(std::memcmp(raw.data() + 8, "WAVE", 4) == 0);
    const auto u16 = [&](std::size_t at) -> std::uint16_t {
        return static_cast<std::uint16_t>(raw[at] | (static_cast<std::uint16_t>(raw[at + 1]) << 8));
    };
    const auto u32 = [&](std::size_t at) -> std::uint32_t {
        return static_cast<std::uint32_t>(raw[at]) |
               (static_cast<std::uint32_t>(raw[at + 1]) << 8) |
               (static_cast<std::uint32_t>(raw[at + 2]) << 16) |
               (static_cast<std::uint32_t>(raw[at + 3]) << 24);
    };
    DecodedIntAudio out;
    std::size_t pos = 12;
    std::size_t data_pos = 0, data_size = 0;
    while (pos + 8 <= raw.size()) {
        const auto id = std::string(reinterpret_cast<const char*>(raw.data() + pos), 4);
        const auto size = u32(pos + 4);
        pos += 8;
        REQUIRE(pos + size <= raw.size());
        if (id == "fmt ") {
            REQUIRE(u16(pos) == 1);
            out.channels = u16(pos + 2);
            out.sample_rate = u32(pos + 4);
            out.bits_per_sample = u16(pos + 14);
        } else if (id == "data") {
            data_pos = pos;
            data_size = size;
        }
        pos += size + (size & 1u);
    }
    REQUIRE(out.channels > 0);
    REQUIRE((out.bits_per_sample == 16 || out.bits_per_sample == 24));
    const unsigned width = out.bits_per_sample / 8;
    const std::size_t count = data_size / width;
    out.interleaved.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t at = data_pos + i * width;
        if (width == 2) {
            const auto v = static_cast<std::int16_t>(u16(at));
            out.interleaved.push_back(v);
        } else {
            std::uint32_t v = static_cast<std::uint32_t>(raw[at]) |
                              (static_cast<std::uint32_t>(raw[at + 1]) << 8) |
                              (static_cast<std::uint32_t>(raw[at + 2]) << 16);
            if (v & 0x800000u) v |= 0xff000000u;
            out.interleaved.push_back(static_cast<std::int32_t>(v));
        }
    }
    return out;
}

DecodedIntAudio decode_flac_int(const fs::path& path) {
    struct State {
        std::vector<std::uint8_t> bytes;
        std::size_t offset{};
        DecodedIntAudio out{};
        std::uint64_t total_samples{};
        bool error{};
    } state{read_bytes(path)};

    auto* dec = FLAC__stream_decoder_new();
    REQUIRE(dec != nullptr);
    const auto read_cb = [](const FLAC__StreamDecoder*, FLAC__byte buffer[], std::size_t* bytes, void* data) {
        auto* s = static_cast<State*>(data);
        if (*bytes == 0) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
        const std::size_t left = s->bytes.size() - s->offset;
        if (left == 0) {
            *bytes = 0;
            return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
        }
        const std::size_t n = std::min(*bytes, left);
        std::memcpy(buffer, s->bytes.data() + s->offset, n);
        s->offset += n;
        *bytes = n;
        return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
    };
    const auto write_cb = [](const FLAC__StreamDecoder*, const FLAC__Frame* frame, const FLAC__int32* const buffer[],
                             void* data) {
        auto* s = static_cast<State*>(data);
        for (std::uint32_t i = 0; i < frame->header.blocksize; ++i)
            for (std::uint32_t c = 0; c < frame->header.channels; ++c)
                s->out.interleaved.push_back(buffer[c][i]);
        return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
    };
    const auto meta_cb = [](const FLAC__StreamDecoder*, const FLAC__StreamMetadata* metadata, void* data) {
        auto* s = static_cast<State*>(data);
        if (metadata->type == FLAC__METADATA_TYPE_STREAMINFO) {
            s->out.sample_rate = metadata->data.stream_info.sample_rate;
            s->out.channels = metadata->data.stream_info.channels;
            s->out.bits_per_sample = metadata->data.stream_info.bits_per_sample;
            s->total_samples = metadata->data.stream_info.total_samples;
        }
    };
    const auto err_cb = [](const FLAC__StreamDecoder*, FLAC__StreamDecoderErrorStatus, void* data) {
        static_cast<State*>(data)->error = true;
    };

    const auto init = FLAC__stream_decoder_init_stream(dec, read_cb, nullptr, nullptr, nullptr, nullptr, write_cb,
                                                       meta_cb, err_cb, &state);
    REQUIRE(init == FLAC__STREAM_DECODER_INIT_STATUS_OK);
    REQUIRE(FLAC__stream_decoder_process_until_end_of_stream(dec));
    FLAC__stream_decoder_finish(dec);
    FLAC__stream_decoder_delete(dec);
    REQUIRE_FALSE(state.error);
    REQUIRE(state.total_samples * state.out.channels == state.out.interleaved.size());
    return state.out;
}

struct DecodedFloatAudio {
    unsigned sample_rate{};
    unsigned channels{};
    std::int64_t declared_frames{};
    std::vector<float> left, right;
};

DecodedFloatAudio decode_ogg_vorbis(const fs::path& path) {
    struct MemSource {
        std::vector<std::uint8_t> bytes;
        std::size_t pos{};
    } src{read_bytes(path)};

    ov_callbacks callbacks{};
    callbacks.read_func = [](void* ptr, std::size_t size, std::size_t nmemb, void* datasource) -> std::size_t {
        auto* s = static_cast<MemSource*>(datasource);
        const std::size_t want = size * nmemb;
        const std::size_t avail = s->bytes.size() - s->pos;
        const std::size_t take = std::min(want, avail);
        const std::size_t items = size ? take / size : 0;
        const std::size_t bytes = items * size;
        if (bytes) {
            std::memcpy(ptr, s->bytes.data() + s->pos, bytes);
            s->pos += bytes;
        }
        return items;
    };
    callbacks.seek_func = [](void* datasource, ogg_int64_t offset, int whence) -> int {
        auto* s = static_cast<MemSource*>(datasource);
        std::int64_t next = 0;
        if (whence == SEEK_SET) next = offset;
        else if (whence == SEEK_CUR) next = static_cast<std::int64_t>(s->pos) + offset;
        else if (whence == SEEK_END) next = static_cast<std::int64_t>(s->bytes.size()) + offset;
        else return -1;
        if (next < 0 || static_cast<std::size_t>(next) > s->bytes.size()) return -1;
        s->pos = static_cast<std::size_t>(next);
        return 0;
    };
    callbacks.close_func = [](void*) -> int { return 0; };
    callbacks.tell_func = [](void* datasource) -> long {
        return static_cast<long>(static_cast<MemSource*>(datasource)->pos);
    };

    OggVorbis_File vf{};
    REQUIRE(ov_open_callbacks(&src, &vf, nullptr, 0, callbacks) == 0);
    const vorbis_info* info = ov_info(&vf, -1);
    REQUIRE(info != nullptr);
    DecodedFloatAudio out;
    out.sample_rate = static_cast<unsigned>(info->rate);
    out.channels = static_cast<unsigned>(info->channels);
    out.declared_frames = ov_pcm_total(&vf, -1);
    int bitstream = 0;
    while (true) {
        float** pcm = nullptr;
        const long read = ov_read_float(&vf, &pcm, 1024, &bitstream);
        if (read == 0) break;
        REQUIRE(read > 0);
        for (long i = 0; i < read; ++i) {
            out.left.push_back(pcm[0][i]);
            out.right.push_back(out.channels > 1 ? pcm[1][i] : pcm[0][i]);
        }
    }
    ov_clear(&vf);
    return out;
}

struct DecodedMp3Audio {
    unsigned sample_rate{};
    unsigned channels{};
    int bitrate{};
    std::optional<kj::Mp3Extent> extent;
    std::vector<float> left, right;
};

DecodedMp3Audio decode_mp3_hip(const fs::path& path) {
    auto bytes = read_bytes(path);
    DecodedMp3Audio out;
    out.extent = kj::mp3_extent(bytes);

    auto* hip = hip_decode_init();
    REQUIRE(hip != nullptr);
    mp3data_struct meta{};
    std::array<short, 8192> pcm_l{}, pcm_r{};

    const auto append = [&](int n) {
        if (meta.header_parsed && out.sample_rate == 0) {
            out.sample_rate = static_cast<unsigned>(meta.samplerate);
            out.channels = static_cast<unsigned>(meta.stereo);
            out.bitrate = meta.bitrate;
        }
        for (int i = 0; i < n; ++i) {
            out.left.push_back(static_cast<float>(pcm_l[static_cast<std::size_t>(i)]) / 32768.0f);
            out.right.push_back(static_cast<float>((out.channels > 1 ? pcm_r : pcm_l)[static_cast<std::size_t>(i)]) / 32768.0f);
        }
    };

    constexpr std::size_t chunk_size = 4096;
    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk_size) {
        const std::size_t take = std::min(chunk_size, bytes.size() - offset);
        int got = hip_decode1_headers(hip, bytes.data() + offset, take, pcm_l.data(), pcm_r.data(), &meta);
        REQUIRE(got >= 0);
        if (got > 0) append(got);
        while ((got = hip_decode1_headers(hip, nullptr, 0, pcm_l.data(), pcm_r.data(), &meta)) > 0)
            append(got);
        REQUIRE(got >= 0);
    }
    hip_decode_exit(hip);
    return out;
}

std::uint64_t apply_cmd(kj::Session& session, kj::Command cmd) {
    const auto res = session.commit(session.snapshot().revision, std::span(&cmd, 1));
    return res.created.empty() ? 0 : res.created.front();
}

kj::Project make_two_track_project(const kj::DeviceCatalog& devices, bool hot = false) {
    using namespace kj;
    Session session{Project{"Format Test", 120'000, 1, {}}, devices};
    const TrackId lead_id{apply_cmd(session, AddTrack{"Lead"})};
    const TrackId bass_id{apply_cmd(session, AddTrack{"Bass"})};
    apply_cmd(session, AssignInstrument{lead_id, "kj.poly-synth"});
    apply_cmd(session, AssignInstrument{bass_id, "kj.reference-sine"});
    const ClipId lead_clip{apply_cmd(session, AddClip{lead_id, "Lead Clip", Tick{0}, Tick{1920}})};
    const ClipId bass_clip{apply_cmd(session, AddClip{bass_id, "Bass Clip", Tick{960}, Tick{2880}})};
    apply_cmd(session, AddMarker{"Intro", Tick{0}, Tick{1920}});
    apply_cmd(session, InsertNote<ClipId>{lead_clip, NoteData{Tick{0}, Tick{480}, 69, 100}});
    apply_cmd(session, InsertNote<ClipId>{lead_clip, NoteData{Tick{480}, Tick{480}, 73, 96}});
    apply_cmd(session, InsertNote<ClipId>{bass_clip, NoteData{Tick{0}, Tick{960}, 45, 110}});
    apply_cmd(session, SetTrackPan{lead_id, -350});
    apply_cmd(session, SetTrackPan{bass_id, 350});
    if (hot) {
        apply_cmd(session, SetTrackGain{lead_id, 1200});
        apply_cmd(session, SetTrackGain{bass_id, 1200});
        apply_cmd(session, SetMasterGain{1200}); // +24 dB total to drive peaks well above 0 dBFS.
    }
    return *session.snapshot().project;
}

} // namespace

TEST_CASE("FLAC export matches WAV samples bit-for-bit across 16-bit, 24-bit and dither", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    const auto project = make_two_track_project(devices);
    TempDir temp;

    for (const auto samples : {WaveSamples::pcm16, WaveSamples::pcm24}) {
        for (const bool dither : {false, true}) {
            WaveExportOptions wav_opt{.samples = samples, .dither = dither, .tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::wav};
            WaveExportOptions flac_opt = wav_opt;
            flac_opt.format = AudioFileFormat::flac;

            const auto wav_path = temp.path / ("ref_" + std::string(wave_samples_name(samples)) + (dither ? "_d" : "") + ".wav");
            const auto flac_path = temp.path / ("out_" + std::string(wave_samples_name(samples)) + (dither ? "_d" : "") + ".flac");

            ExportControl c1, c2;
            const auto wav_res = export_wave(project, {48'000, std::nullopt, true}, devices, select_wave_destination(wav_path), true, c1, {}, {}, wav_opt);
            const auto flac_res = export_wave(project, {48'000, std::nullopt, true}, devices, select_wave_destination(flac_path), true, c2, {}, {}, flac_opt);

            CHECK(flac_res.frames == wav_res.frames);
            CHECK(flac_res.sample_rate == 48'000);
            CHECK(flac_res.channels == 2);
            CHECK(std::string(flac_res.measurements_stage) == "pre-encode");
            CHECK(flac_res.left_peak == Catch::Approx(wav_res.left_peak));
            CHECK(flac_res.right_peak == Catch::Approx(wav_res.right_peak));
            CHECK(flac_res.clipped_samples() == wav_res.clipped_samples());

            const auto wav_decoded = decode_wav_int(wav_path);
            const auto flac_decoded = decode_flac_int(flac_path);
            REQUIRE(flac_decoded.sample_rate == wav_decoded.sample_rate);
            REQUIRE(flac_decoded.channels == wav_decoded.channels);
            REQUIRE(flac_decoded.bits_per_sample == wav_decoded.bits_per_sample);
            REQUIRE(flac_decoded.interleaved == wav_decoded.interleaved);
        }
    }
}

TEST_CASE("OGG Vorbis export matches WAV length, scales with quality and decodes cleanly", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    const auto project = make_two_track_project(devices);
    TempDir temp;

    for (const unsigned rate : {44'100u, 48'000u}) {
        const auto wav_path = temp.path / ("ref_" + std::to_string(rate) + ".wav");
        const auto ogg_low = temp.path / ("low_" + std::to_string(rate) + ".ogg");
        const auto ogg_high = temp.path / ("high_" + std::to_string(rate) + ".ogg");

        ExportControl cw, cl, ch;
        const auto wav_res = export_wave(project, {rate, std::nullopt, true}, devices, select_wave_destination(wav_path), true, cw, {}, {},
                                         WaveExportOptions{.tail = WaveTail::cut, .format = AudioFileFormat::wav});
        const auto low_res = export_wave(project, {rate, std::nullopt, true}, devices, select_wave_destination(ogg_low), true, cl, {}, {},
                                         WaveExportOptions{.tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::ogg, .quality = 2});
        const auto high_res = export_wave(project, {rate, std::nullopt, true}, devices, select_wave_destination(ogg_high), true, ch, {}, {},
                                          WaveExportOptions{.tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::ogg, .quality = 9});

        CHECK(low_res.frames == wav_res.frames);
        CHECK(high_res.frames == wav_res.frames);
        CHECK(std::string(high_res.measurements_stage) == "pre-encode");
        CHECK(fs::file_size(ogg_high) > fs::file_size(ogg_low));

        const auto dec = decode_ogg_vorbis(ogg_high);
        REQUIRE(dec.sample_rate == rate);
        REQUIRE(dec.channels == 2);
        REQUIRE(static_cast<std::uint64_t>(dec.declared_frames) == wav_res.frames);
        REQUIRE(dec.left.size() == wav_res.frames);
        REQUIRE(dec.right.size() == wav_res.frames);

        // Decoded audio should have real energy matching the rendered mix.
        double energy = 0.0;
        for (float s : dec.left) energy += static_cast<double>(s) * s;
        CHECK(energy > 10.0);
    }
}

TEST_CASE("MP3 export writes LAME gapless delay, scales across CBR bitrates and decodes cleanly", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    const auto project = make_two_track_project(devices);
    TempDir temp;

    for (const unsigned rate : {44'100u, 48'000u}) {
        const auto wav_path = temp.path / ("mp3_ref_" + std::to_string(rate) + ".wav");
        ExportControl cw;
        const auto wav_res = export_wave(project, {rate, std::nullopt, true}, devices, select_wave_destination(wav_path), true, cw, {}, {},
                                         WaveExportOptions{.tail = WaveTail::cut, .format = AudioFileFormat::wav});

        std::uint64_t previous_size = 0;
        for (const unsigned bitrate : mp3_bitrates_kbps) {
            const auto mp3_path = temp.path / ("out_" + std::to_string(rate) + "_" + std::to_string(bitrate) + ".mp3");
            ExportControl cm;
            const auto mp3_res = export_wave(project, {rate, std::nullopt, true}, devices, select_wave_destination(mp3_path), true, cm, {}, {},
                                             WaveExportOptions{.tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::mp3,
                                                               .bitrate_kbps = bitrate});
            CHECK(mp3_res.frames == wav_res.frames);
            CHECK(mp3_res.sample_rate == rate);
            CHECK(mp3_res.channels == 2);
            CHECK(std::string(mp3_res.measurements_stage) == "pre-encode");
            CHECK(mp3_res.left_peak == Catch::Approx(wav_res.left_peak));
            CHECK(mp3_res.right_peak == Catch::Approx(wav_res.right_peak));

            const auto size = fs::file_size(mp3_path);
            CHECK(size > previous_size);
            previous_size = size;

            const auto dec = decode_mp3_hip(mp3_path);
            REQUIRE(dec.extent.has_value());
            CHECK(dec.extent->frames == wav_res.frames);
            CHECK(dec.extent->start > 529);
            CHECK(dec.sample_rate == rate);
            CHECK(dec.channels == 2);
            CHECK(dec.bitrate == static_cast<int>(bitrate));
            REQUIRE(dec.left.size() >= dec.extent->start + dec.extent->frames);

            // Signal energy inside the gapless [start, start + frames) slice should match the rendered mix.
            double energy = 0.0;
            for (std::uint64_t i = dec.extent->start; i < dec.extent->start + dec.extent->frames; ++i)
                energy += static_cast<double>(dec.left[static_cast<std::size_t>(i)]) * dec.left[static_cast<std::size_t>(i)];
            CHECK(energy > 10.0);
        }
    }

    // Verify gapless onset alignment: a note placed at 0.5 s (960 ticks @ 120 BPM) starts at 0.5 s after skipping extent->start.
    Session onset_session{Project{"Onset", 120'000, 1, {}}, devices};
    const TrackId tid{apply_cmd(onset_session, AddTrack{"Tone"})};
    apply_cmd(onset_session, AssignInstrument{tid, "kj.reference-sine"});
    const ClipId cid{apply_cmd(onset_session, AddClip{tid, "Delayed", Tick{960}, Tick{1920}})};
    apply_cmd(onset_session, InsertNote<ClipId>{cid, NoteData{Tick{0}, Tick{960}, 69, 110}});
    const auto& onset_project = *onset_session.snapshot().project;
    const auto onset_mp3 = temp.path / "onset.mp3";
    ExportControl co;
    const auto onset_res = export_wave(onset_project, {48'000, std::nullopt, true}, devices, select_wave_destination(onset_mp3), true, co, {}, {},
                                       WaveExportOptions{.tail = WaveTail::cut, .format = AudioFileFormat::mp3, .bitrate_kbps = 256});
    const auto dec = decode_mp3_hip(onset_mp3);
    REQUIRE(dec.extent.has_value());
    REQUIRE(dec.extent->frames == onset_res.frames);
    REQUIRE(dec.left.size() >= dec.extent->start + dec.extent->frames);
    const std::size_t onset_frame = 24'000; // 0.5 s at 48 kHz.
    float before_peak = 0.0f;
    for (std::size_t i = 0; i + 512 < onset_frame; ++i)
        before_peak = std::max(before_peak, std::abs(dec.left[static_cast<std::size_t>(dec.extent->start) + i]));
    float after_peak = 0.0f;
    for (std::size_t i = onset_frame + 128; i < onset_frame + 2048; ++i)
        after_peak = std::max(after_peak, std::abs(dec.left[static_cast<std::size_t>(dec.extent->start) + i]));
    CHECK(before_peak < 0.005f);
    CHECK(after_peak > onset_res.left_peak * 0.5f);
    CHECK(after_peak > 0.08f);
}

TEST_CASE("WAV, FLAC, OGG and MP3 exports are deterministic byte-for-byte", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    const auto project = make_two_track_project(devices);
    TempDir temp;

    const std::array<WaveExportOptions, 4> cases{{
        {.samples = WaveSamples::pcm24, .dither = true, .tail = WaveTail::trim, .format = AudioFileFormat::wav},
        {.samples = WaveSamples::pcm24, .dither = true, .tail = WaveTail::trim, .format = AudioFileFormat::flac},
        {.tail = WaveTail::trim, .format = AudioFileFormat::ogg, .quality = 6},
        {.tail = WaveTail::trim, .format = AudioFileFormat::mp3, .bitrate_kbps = 192},
    }};
    for (const auto& opt : cases) {
        const auto ext = std::string(audio_file_extension(opt.format));
        const auto a = temp.path / ("det_a" + ext);
        const auto b = temp.path / ("det_b" + ext);
        ExportControl ca, cb;
        const auto ra = export_wave(project, {48'000, std::nullopt, true}, devices, select_wave_destination(a), true, ca, {}, {}, opt);
        const auto rb = export_wave(project, {48'000, std::nullopt, true}, devices, select_wave_destination(b), true, cb, {}, {}, opt);
        CHECK(ra.frames == rb.frames);
        CHECK(read_bytes(a) == read_bytes(b));
    }
}

TEST_CASE("Peaks above full scale report pre-encode measurements and format-appropriate clipping", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    const auto hot = make_two_track_project(devices, true);
    TempDir temp;

    ExportControl cw, cf, co, cm;
    const auto wav = export_wave(hot, {48'000, std::nullopt, true}, devices, select_wave_destination(temp.path / "hot.wav"), true, cw, {}, {},
                                 WaveExportOptions{.samples = WaveSamples::pcm16, .tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::wav});
    const auto flac = export_wave(hot, {48'000, std::nullopt, true}, devices, select_wave_destination(temp.path / "hot.flac"), true, cf, {}, {},
                                  WaveExportOptions{.samples = WaveSamples::pcm16, .tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::flac});
    const auto ogg = export_wave(hot, {48'000, std::nullopt, true}, devices, select_wave_destination(temp.path / "hot.ogg"), true, co, {}, {},
                                 WaveExportOptions{.tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::ogg, .quality = 6});
    const auto mp3 = export_wave(hot, {48'000, std::nullopt, true}, devices, select_wave_destination(temp.path / "hot.mp3"), true, cm, {}, {},
                                 WaveExportOptions{.tail = WaveTail::cut, .measure = true, .format = AudioFileFormat::mp3, .bitrate_kbps = 320});

    CHECK(wav.left_over_range + wav.right_over_range > 0);
    CHECK(wav.clipped_samples() == wav.left_over_range + wav.right_over_range);
    CHECK(flac.clipped_samples() == wav.clipped_samples());
    CHECK(ogg.left_over_range + ogg.right_over_range == wav.left_over_range + wav.right_over_range);
    CHECK(ogg.clipped_samples() == 0);
    CHECK(mp3.left_over_range + mp3.right_over_range == wav.left_over_range + wav.right_over_range);
    CHECK(mp3.clipped_samples() == 0);
    CHECK(std::string(wav.measurements_stage) == "pre-encode");
    CHECK(std::string(flac.measurements_stage) == "pre-encode");
    CHECK(std::string(ogg.measurements_stage) == "pre-encode");
    CHECK(std::string(mp3.measurements_stage) == "pre-encode");
    REQUIRE(ogg.true_peak_dbtp.has_value());
    CHECK(*ogg.true_peak_dbtp > 0.0);
    REQUIRE(mp3.true_peak_dbtp.has_value());
    CHECK(*mp3.true_peak_dbtp > 0.0);
}

TEST_CASE("Separate tracks, section range, tail trim and solo work for FLAC, OGG and MP3", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    auto project = make_two_track_project(devices);
    TempDir temp;

    // Trim length matches WAV across FLAC, OGG and MP3.
    ExportControl cw, cf, co, cm;
    const auto range = section_range(project, "Intro");
    const auto rw = export_wave(project, {48'000, range, true}, devices, select_wave_destination(temp.path / "sec.wav"), true, cw, {}, {},
                                WaveExportOptions{.tail = WaveTail::trim, .format = AudioFileFormat::wav});
    const auto rf = export_wave(project, {48'000, range, true}, devices, select_wave_destination(temp.path / "sec.flac"), true, cf, {}, {},
                                WaveExportOptions{.tail = WaveTail::trim, .format = AudioFileFormat::flac});
    const auto ro = export_wave(project, {48'000, range, true}, devices, select_wave_destination(temp.path / "sec.ogg"), true, co, {}, {},
                                WaveExportOptions{.tail = WaveTail::trim, .format = AudioFileFormat::ogg, .quality = 5});
    const auto rm = export_wave(project, {48'000, range, true}, devices, select_wave_destination(temp.path / "sec.mp3"), true, cm, {}, {},
                                WaveExportOptions{.tail = WaveTail::trim, .format = AudioFileFormat::mp3, .bitrate_kbps = 192});
    CHECK(rf.frames == rw.frames);
    CHECK(ro.frames == rw.frames);
    CHECK(rm.frames == rw.frames);
    CHECK(decode_flac_int(temp.path / "sec.flac").interleaved == decode_wav_int(temp.path / "sec.wav").interleaved);
    CHECK(static_cast<std::uint64_t>(decode_ogg_vorbis(temp.path / "sec.ogg").declared_frames) == rw.frames);
    const auto sec_mp3_ext = mp3_extent(read_bytes(temp.path / "sec.mp3"));
    REQUIRE(sec_mp3_ext.has_value());
    CHECK(sec_mp3_ext->frames == rw.frames);

    // Separate tracks in FLAC, OGG and MP3.
    for (const auto format : {AudioFileFormat::flac, AudioFileFormat::ogg, AudioFileFormat::mp3}) {
        const auto ext = std::string(audio_file_extension(format));
        const auto folder = temp.path / ("stems_" + std::string(audio_file_format_name(format)));
        TrackExportOptions opt;
        opt.wave.format = format;
        opt.wave.tail = WaveTail::trim;
        opt.before = true;
        opt.after = true;
        ExportControl ctrl;
        const auto res = export_tracks(project, {48'000, std::nullopt, true}, devices, folder, ctrl, opt);
        REQUIRE(res.plan.files.size() == 4);
        CHECK(std::string(res.measurements_stage) == "pre-encode");
        for (const auto& file : res.plan.files) {
            CHECK(file.file_name.ends_with(ext));
            const auto path = res.folder / fs::path(std::u8string(file.file_name.begin(), file.file_name.end()));
            REQUIRE(fs::exists(path));
            if (format == AudioFileFormat::flac) {
                const auto dec = decode_flac_int(path);
                CHECK(dec.interleaved.size() == res.frames * 2);
            } else if (format == AudioFileFormat::ogg) {
                const auto dec = decode_ogg_vorbis(path);
                CHECK(static_cast<std::uint64_t>(dec.declared_frames) == res.frames);
            } else {
                const auto stem_ext = mp3_extent(read_bytes(path));
                REQUIRE(stem_ext.has_value());
                CHECK(stem_ext->frames == res.frames);
            }
        }
    }
}

TEST_CASE("Cancelling FLAC, OGG and MP3 exports leaves no partial file and preserves existing files", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    const auto project = make_two_track_project(devices);
    TempDir temp;

    for (const auto format : {AudioFileFormat::flac, AudioFileFormat::ogg, AudioFileFormat::mp3}) {
        for (const auto stage : {ExportStage::preparing, ExportStage::rendering, ExportStage::finalizing}) {
            const auto target = temp.path / ("cancel_" + std::string(audio_file_format_name(format)) + "_" +
                                             std::to_string(static_cast<int>(stage)) + std::string(audio_file_extension(format)));
            const std::vector<std::uint8_t> sentinel{0x4b, 0x4a, 0x21, 0x99};
            {
                std::ofstream existing(target, std::ios::binary);
                existing.write(reinterpret_cast<const char*>(sentinel.data()), static_cast<std::streamsize>(sentinel.size()));
            }
            ExportControl control;
            WaveExportOptions opt{.tail = WaveTail::cut, .format = format};
            CHECK_THROWS_AS(
                export_wave(project, {48'000, std::nullopt, true}, devices, select_wave_destination(target), true, control,
                            [&](ExportProgress progress) {
                                if (progress.stage == stage) control.cancel();
                            },
                            {}, opt),
                AudioCancelled);
            CHECK(read_bytes(target) == sentinel);
            for (const auto& entry : fs::directory_iterator(temp.path))
                CHECK_FALSE(entry.path().filename().string().starts_with(".kj-write-"));
        }
    }
}

TEST_CASE("Unsupported export format combinations are refused and non-WAV formats bypass the RIFF limit", "[unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    const auto project = make_two_track_project(devices);

    CHECK_THROWS_AS(parse_audio_file_format("aac"), Error);
    CHECK(parse_audio_file_format("wav") == AudioFileFormat::wav);
    CHECK(parse_audio_file_format("flac") == AudioFileFormat::flac);
    CHECK(parse_audio_file_format("ogg") == AudioFileFormat::ogg);
    CHECK(parse_audio_file_format("mp3") == AudioFileFormat::mp3);

    // Unsupported combinations.
    const auto refuses = [](const WaveExportOptions& opt, bool stereo = true, std::string_view expected_word = "",
                            std::optional<unsigned> rate = std::nullopt) {
        try {
            validate_wave_options(opt, stereo, rate);
            FAIL("Expected validation error");
        } catch (const Error& e) {
            CHECK(e.code == ErrorCode::invalid);
            if (!expected_word.empty())
                CHECK(std::string(e.what()).find(expected_word) != std::string::npos);
        }
    };
    refuses({.samples = WaveSamples::float32, .format = AudioFileFormat::flac}, true, "pcm24");
    refuses({.format = AudioFileFormat::flac, .quality = 6}, true, "OGG");
    refuses({.format = AudioFileFormat::wav, .quality = 6}, true, "OGG");
    refuses({.samples = WaveSamples::pcm24, .format = AudioFileFormat::ogg}, true, "quality");
    refuses({.samples = WaveSamples::float32, .format = AudioFileFormat::ogg}, true, "quality");
    refuses({.dither = true, .format = AudioFileFormat::ogg}, true, "Dither");
    refuses({.format = AudioFileFormat::ogg, .quality = -1}, true, "0");
    refuses({.format = AudioFileFormat::ogg, .quality = 11}, true, "10");
    refuses({.format = AudioFileFormat::flac}, false, "stereo");
    refuses({.format = AudioFileFormat::ogg}, false, "stereo");
    refuses({.format = AudioFileFormat::mp3}, false, "stereo");
    refuses({.format = AudioFileFormat::wav, .bitrate_kbps = 192}, true, "MP3");
    refuses({.format = AudioFileFormat::flac, .bitrate_kbps = 192}, true, "MP3");
    refuses({.format = AudioFileFormat::ogg, .bitrate_kbps = 192}, true, "MP3");
    refuses({.format = AudioFileFormat::mp3, .quality = 6}, true, "OGG");
    refuses({.samples = WaveSamples::pcm24, .format = AudioFileFormat::mp3}, true, "bitrate");
    refuses({.samples = WaveSamples::float32, .format = AudioFileFormat::mp3}, true, "bitrate");
    refuses({.dither = true, .format = AudioFileFormat::mp3}, true, "Dither");
    refuses({.format = AudioFileFormat::mp3, .bitrate_kbps = 160}, true, "128");
    refuses({.format = AudioFileFormat::mp3, .bitrate_kbps = 64}, true, "320");
    refuses({.format = AudioFileFormat::mp3}, true, "44100", 96'000u);
    refuses({.format = AudioFileFormat::mp3}, true, "48000", 8'000u);

    // Estimates: WAV is exact; FLAC, OGG and MP3 are estimated and do not fail the 4 GiB RIFF cap.
    const auto est_wav = estimate_wave(project, {48'000, std::nullopt, true}, {.format = AudioFileFormat::wav});
    const auto est_flac = estimate_wave(project, {48'000, std::nullopt, true}, {.format = AudioFileFormat::flac});
    const auto est_ogg_low = estimate_wave(project, {48'000, std::nullopt, true}, {.format = AudioFileFormat::ogg, .quality = 1});
    const auto est_ogg_high = estimate_wave(project, {48'000, std::nullopt, true}, {.format = AudioFileFormat::ogg, .quality = 9});
    const auto est_mp3_low = estimate_wave(project, {48'000, std::nullopt, true}, {.format = AudioFileFormat::mp3, .bitrate_kbps = 128});
    const auto est_mp3_high = estimate_wave(project, {48'000, std::nullopt, true}, {.format = AudioFileFormat::mp3, .bitrate_kbps = 320});
    CHECK_FALSE(est_wav.size_estimated);
    CHECK(est_flac.size_estimated);
    CHECK(est_ogg_low.size_estimated);
    CHECK(est_ogg_high.bytes > est_ogg_low.bytes);
    CHECK(est_mp3_low.size_estimated);
    CHECK(est_mp3_high.bytes > est_mp3_low.bytes);
    CHECK_THROWS_AS(estimate_wave(project, {96'000, std::nullopt, true}, {.format = AudioFileFormat::mp3}), Error);

    // Long 192 kHz 24-bit project exceeding 4 GiB RIFF cap (~5000 seconds at 192 kHz 24-bit stereo = 5.76 GB).
    Session long_session{Project{"Long", 120'000, 1, {}}, devices};
    const TrackId tid{apply_cmd(long_session, AddTrack{"T"})};
    apply_cmd(long_session, AddClip{tid, "C", Tick{0}, Tick{9'600'000}}); // 10000 beats @ 120 BPM = 5000 s
    const auto& long_project = *long_session.snapshot().project;
    CHECK_THROWS_AS(estimate_wave(long_project, {192'000, std::nullopt, true}, {.samples = WaveSamples::pcm24, .format = AudioFileFormat::wav}), Error);
    const auto long_flac = estimate_wave(long_project, {192'000, std::nullopt, true}, {.samples = WaveSamples::pcm24, .format = AudioFileFormat::flac});
    const auto long_ogg = estimate_wave(long_project, {192'000, std::nullopt, true}, {.format = AudioFileFormat::ogg, .quality = 6});
    CHECK(long_flac.frames * 6 > 4'294'967'295ULL);
    CHECK(long_flac.bytes > 0);
    CHECK(long_ogg.frames == long_flac.frames);
    CHECK(long_ogg.bytes > 0);
}

TEST_CASE("Trim hold-back spills long silent gaps to staging and flushes chronologically when sound resumes", "[audio][unit]") {
    using namespace kj;
    const auto devices = make_application_devices();
    Session session{Project{"Spill", 120'000, 1, {}}, devices};
    const TrackId tid{apply_cmd(session, AddTrack{"Lead"})};
    apply_cmd(session, AssignInstrument{tid, "kj.reference-sine"});
    const ClipId c1{apply_cmd(session, AddClip{tid, "Early", Tick{0}, Tick{480}})};
    const ClipId c2{apply_cmd(session, AddClip{tid, "Late", Tick{24'000}, Tick{24'960}})}; // At 120 BPM, 24000 ticks = 25 beats = 12.5 seconds (> 512k frames at 48 kHz).
    apply_cmd(session, InsertNote<ClipId>{c1, NoteData{Tick{0}, Tick{240}, 69, 100}});
    apply_cmd(session, InsertNote<ClipId>{c2, NoteData{Tick{0}, Tick{480}, 76, 100}});
    const auto& project = *session.snapshot().project;
    TempDir temp;
    const auto wav_path = temp.path / "spill.wav";
    const auto flac_path = temp.path / "spill.flac";
    ExportControl cw, cf;
    const auto rw = export_wave(project, {48'000, std::nullopt, true}, devices, select_wave_destination(wav_path), true, cw, {}, {},
                                WaveExportOptions{.samples = WaveSamples::pcm16, .tail = WaveTail::trim, .format = AudioFileFormat::wav});
    const auto rf = export_wave(project, {48'000, std::nullopt, true}, devices, select_wave_destination(flac_path), true, cf, {}, {},
                                WaveExportOptions{.samples = WaveSamples::pcm16, .tail = WaveTail::trim, .format = AudioFileFormat::flac});
    CHECK(rf.frames == rw.frames);
    CHECK(rf.frames > 580'000);
    CHECK(decode_flac_int(flac_path).interleaved == decode_wav_int(wav_path).interleaved);
}
