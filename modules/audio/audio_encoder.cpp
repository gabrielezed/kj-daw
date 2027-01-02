#include "audio_encoder.hpp"

#include <FLAC/stream_encoder.h>
#include <lame.h>
#include <ogg/ogg.h>
#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstring>

namespace kj {
namespace {

constexpr int ogg_deterministic_serial = 0x4B4A4F47; // "KJOG"
void silent_lame_report(const char*, va_list) {}

class WaveFileEncoder final : public AudioFileEncoder {
public:
    WaveFileEncoder(StagedFile& file, const WaveExportOptions& options, unsigned rate, std::uint64_t max_frames,
                    std::uint64_t dither_stream, std::size_t flush_bytes)
        : max_frames_(max_frames), use_dither_(options.dither), dither_(dither_stream),
          writer_(file, options.samples, rate, options.mono ? 1u : 2u, max_frames, flush_bytes, options.loop) {}

    void write(std::span<const float> left, std::span<const float> right, std::stop_token stop) override {
        if (left.empty()) return;
        writer_.append(left, right, use_dither_ ? &dither_ : nullptr, stop);
        encoded_ += left.size();
    }

    void finish(std::uint64_t final_frames, std::stop_token stop) override {
        check_audio_stop(stop);
        if (encoded_ != final_frames)
            throw Error(ErrorCode::io, "Encoded frame count does not match WAV export length");
        if (final_frames < max_frames_) writer_.shorten(final_frames, stop);
        writer_.seal(stop);
    }

    std::uint64_t encoded_frames() const noexcept override { return encoded_; }

private:
    std::uint64_t max_frames_;
    bool use_dither_;
    Dither dither_;
    WaveWriter writer_;
    std::uint64_t encoded_{};
};

class FlacFileEncoder final : public AudioFileEncoder {
public:
    FlacFileEncoder(StagedFile& file, const WaveExportOptions& options, unsigned rate, std::uint64_t dither_stream)
        : file_(file), samples_(options.samples), channels_(options.mono ? 1u : 2u), use_dither_(options.dither),
          dither_(dither_stream), encoder_(FLAC__stream_encoder_new()) {
        if (!encoder_) throw Error(ErrorCode::io, "Cannot allocate FLAC encoder");
        const unsigned bits = samples_ == WaveSamples::pcm16 ? 16u : 24u;
        bool ok = FLAC__stream_encoder_set_channels(encoder_, channels_) &&
                  FLAC__stream_encoder_set_bits_per_sample(encoder_, bits) &&
                  FLAC__stream_encoder_set_sample_rate(encoder_, rate) &&
                  FLAC__stream_encoder_set_compression_level(encoder_, 5) &&
                  FLAC__stream_encoder_set_total_samples_estimate(encoder_, 0);
        if (!ok) {
            cleanup();
            throw Error(ErrorCode::invalid, "Unsupported FLAC export settings");
        }
        const auto status = FLAC__stream_encoder_init_stream(
            encoder_, &FlacFileEncoder::on_write, &FlacFileEncoder::on_seek, &FlacFileEncoder::on_tell, nullptr, this);
        if (status != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
            cleanup();
            throw Error(ErrorCode::io, "Cannot initialize FLAC encoder");
        }
    }

    ~FlacFileEncoder() override { cleanup(); }

    void write(std::span<const float> left, std::span<const float> right, std::stop_token stop) override {
        check_audio_stop(stop);
        if (left.empty()) return;
        pcm_.resize(left.size() * channels_);
        Dither* d = use_dither_ ? &dither_ : nullptr;
        for (std::size_t i = 0; i < left.size(); ++i) {
            pcm_[channels_ * i] = static_cast<FLAC__int32>(quantize_integer_sample(left[i], samples_, d));
            if (channels_ == 2)
                pcm_[channels_ * i + 1] = static_cast<FLAC__int32>(quantize_integer_sample(right[i], samples_, d));
        }
        if (!FLAC__stream_encoder_process_interleaved(encoder_, pcm_.data(), static_cast<std::uint32_t>(left.size())))
            throw Error(ErrorCode::io, "FLAC encode failed. Check free space and destination access.");
        encoded_ += left.size();
    }

    void finish(std::uint64_t final_frames, std::stop_token stop) override {
        check_audio_stop(stop);
        if (encoded_ != final_frames)
            throw Error(ErrorCode::io, "Encoded frame count does not match FLAC export length");
        const bool ok = FLAC__stream_encoder_finish(encoder_);
        cleanup();
        if (!ok || !file_.stream())
            throw Error(ErrorCode::io, "FLAC finalization failed. Check free space and destination access.");
        file_.seal_variable();
        check_audio_stop(stop);
    }

    std::uint64_t encoded_frames() const noexcept override { return encoded_; }

private:
    StagedFile& file_;
    WaveSamples samples_;
    unsigned channels_;
    bool use_dither_;
    Dither dither_;
    FLAC__StreamEncoder* encoder_{};
    std::vector<FLAC__int32> pcm_;
    std::uint64_t encoded_{};

    void cleanup() noexcept {
        if (encoder_) {
            FLAC__stream_encoder_delete(encoder_);
            encoder_ = nullptr;
        }
    }

    static FLAC__StreamEncoderWriteStatus on_write(const FLAC__StreamEncoder*, const FLAC__byte buffer[],
                                                   std::size_t bytes, std::uint32_t, std::uint32_t,
                                                   void* client_data) {
        auto* self = static_cast<FlacFileEncoder*>(client_data);
        if (!self->file_.stream().write(reinterpret_cast<const char*>(buffer), static_cast<std::streamsize>(bytes)))
            return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
        return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
    }

    static FLAC__StreamEncoderSeekStatus on_seek(const FLAC__StreamEncoder*, FLAC__uint64 absolute_byte_offset,
                                                 void* client_data) {
        auto* self = static_cast<FlacFileEncoder*>(client_data);
        self->file_.stream().seekp(static_cast<std::streamoff>(absolute_byte_offset), std::ios::beg);
        return self->file_.stream() ? FLAC__STREAM_ENCODER_SEEK_STATUS_OK : FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;
    }

    static FLAC__StreamEncoderTellStatus on_tell(const FLAC__StreamEncoder*, FLAC__uint64* absolute_byte_offset,
                                                 void* client_data) {
        auto* self = static_cast<FlacFileEncoder*>(client_data);
        const auto pos = self->file_.stream().tellp();
        if (pos < 0) return FLAC__STREAM_ENCODER_TELL_STATUS_ERROR;
        *absolute_byte_offset = static_cast<FLAC__uint64>(pos);
        return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
    }
};

class VorbisFileEncoder final : public AudioFileEncoder {
public:
    VorbisFileEncoder(StagedFile& file, const WaveExportOptions& options, unsigned rate)
        : file_(file), channels_(options.mono ? 1u : 2u) {
        vorbis_info_init(&vi_);
        const int quality = options.quality.value_or(vorbis_quality_default);
        const float q = static_cast<float>(quality) * 0.1f;
        if (vorbis_encode_init_vbr(&vi_, static_cast<long>(channels_), static_cast<long>(rate), q) != 0) {
            vorbis_info_clear(&vi_);
            throw Error(ErrorCode::invalid, "Unsupported OGG Vorbis sample rate or quality");
        }
        vorbis_comment_init(&vc_);
        comment_ready_ = true;
        if (vorbis_analysis_init(&vd_, &vi_) != 0) {
            cleanup();
            throw Error(ErrorCode::io, "Cannot initialize OGG Vorbis encoder");
        }
        dsp_ready_ = true;
        if (vorbis_block_init(&vd_, &vb_) != 0) {
            cleanup();
            throw Error(ErrorCode::io, "Cannot initialize OGG Vorbis block state");
        }
        block_ready_ = true;
        if (ogg_stream_init(&os_, ogg_deterministic_serial) != 0) {
            cleanup();
            throw Error(ErrorCode::io, "Cannot initialize OGG stream");
        }
        ogg_ready_ = true;

        ogg_packet header{}, header_comm{}, header_code{};
        if (vorbis_analysis_headerout(&vd_, &vc_, &header, &header_comm, &header_code) != 0) {
            cleanup();
            throw Error(ErrorCode::io, "Cannot build OGG Vorbis headers");
        }
        ogg_stream_packetin(&os_, &header);
        ogg_stream_packetin(&os_, &header_comm);
        ogg_stream_packetin(&os_, &header_code);
        ogg_page page{};
        while (ogg_stream_flush(&os_, &page) != 0) write_page(page);
    }

    ~VorbisFileEncoder() override { cleanup(); }

    void write(std::span<const float> left, std::span<const float> right, std::stop_token stop) override {
        check_audio_stop(stop);
        if (left.empty()) return;
        float** buffer = vorbis_analysis_buffer(&vd_, static_cast<int>(left.size()));
        std::memcpy(buffer[0], left.data(), left.size() * sizeof(float));
        if (channels_ == 2) std::memcpy(buffer[1], right.data(), right.size() * sizeof(float));
        if (vorbis_analysis_wrote(&vd_, static_cast<int>(left.size())) != 0)
            throw Error(ErrorCode::io, "OGG Vorbis encode failed");
        drain(stop, false);
        encoded_ += left.size();
    }

    void finish(std::uint64_t final_frames, std::stop_token stop) override {
        check_audio_stop(stop);
        if (encoded_ != final_frames)
            throw Error(ErrorCode::io, "Encoded frame count does not match OGG Vorbis export length");
        if (vorbis_analysis_wrote(&vd_, 0) != 0)
            throw Error(ErrorCode::io, "OGG Vorbis finalization failed");
        drain(stop, true);
        ogg_page page{};
        while (ogg_stream_flush(&os_, &page) != 0) write_page(page);
        cleanup();
        if (!eos_ || !file_.stream())
            throw Error(ErrorCode::io, "OGG Vorbis write is incomplete");
        file_.seal_variable();
        check_audio_stop(stop);
    }

    std::uint64_t encoded_frames() const noexcept override { return encoded_; }

private:
    StagedFile& file_;
    unsigned channels_;
    ogg_stream_state os_{};
    vorbis_info vi_{};
    vorbis_comment vc_{};
    vorbis_dsp_state vd_{};
    vorbis_block vb_{};
    bool comment_ready_{}, dsp_ready_{}, block_ready_{}, ogg_ready_{};
    bool eos_{};
    std::uint64_t encoded_{};

    void cleanup() noexcept {
        if (ogg_ready_) { ogg_stream_clear(&os_); ogg_ready_ = false; }
        if (block_ready_) { vorbis_block_clear(&vb_); block_ready_ = false; }
        if (dsp_ready_) { vorbis_dsp_clear(&vd_); dsp_ready_ = false; }
        if (comment_ready_) { vorbis_comment_clear(&vc_); comment_ready_ = false; }
        vorbis_info_clear(&vi_);
    }

    void write_page(const ogg_page& page) {
        if (!file_.stream().write(reinterpret_cast<const char*>(page.header), static_cast<std::streamsize>(page.header_len)) ||
            !file_.stream().write(reinterpret_cast<const char*>(page.body), static_cast<std::streamsize>(page.body_len)))
            throw Error(ErrorCode::io, "OGG Vorbis write failed. Check free space and destination access.");
    }

    void drain(std::stop_token stop, bool flushing) {
        ogg_packet packet{};
        ogg_page page{};
        while (vorbis_analysis_blockout(&vd_, &vb_) == 1) {
            check_audio_stop(stop);
            vorbis_analysis(&vb_, nullptr);
            vorbis_bitrate_addblock(&vb_);
            while (vorbis_bitrate_flushpacket(&vd_, &packet) == 1) {
                ogg_stream_packetin(&os_, &packet);
                while (!eos_) {
                    const int result = flushing ? ogg_stream_flush(&os_, &page) : ogg_stream_pageout(&os_, &page);
                    if (result == 0) break;
                    write_page(page);
                    if (ogg_page_eos(&page)) eos_ = true;
                }
            }
        }
    }
};

class Mp3FileEncoder final : public AudioFileEncoder {
public:
    Mp3FileEncoder(StagedFile& file, const WaveExportOptions& options, unsigned rate)
        : file_(file), channels_(options.mono ? 1u : 2u), gfp_(lame_init()) {
        if (!gfp_) throw Error(ErrorCode::io, "Cannot allocate MP3 encoder");
        const auto bitrate = options.bitrate_kbps.value_or(mp3_bitrate_default_kbps);
        lame_set_errorf(gfp_, silent_lame_report);
        lame_set_debugf(gfp_, silent_lame_report);
        lame_set_msgf(gfp_, silent_lame_report);
        lame_set_num_channels(gfp_, static_cast<int>(channels_));
        lame_set_in_samplerate(gfp_, static_cast<int>(rate));
        lame_set_out_samplerate(gfp_, static_cast<int>(rate));
        lame_set_mode(gfp_, channels_ == 1 ? MONO : JOINT_STEREO);
        lame_set_VBR(gfp_, vbr_off);
        lame_set_brate(gfp_, static_cast<int>(bitrate));
        lame_set_quality(gfp_, 2);
        lame_set_bWriteVbrTag(gfp_, 1);
        lame_set_write_id3tag_automatic(gfp_, 0);
        if (lame_init_params(gfp_) < 0) {
            cleanup();
            throw Error(ErrorCode::invalid, "Unsupported MP3 export settings");
        }
    }

    ~Mp3FileEncoder() override { cleanup(); }

    void write(std::span<const float> left, std::span<const float> right, std::stop_token stop) override {
        check_audio_stop(stop);
        if (left.empty()) return;
        const std::size_t need = std::max<std::size_t>(8192, left.size() * 5 / 4 + 7200);
        if (buffer_.size() < need) buffer_.resize(need);
        const int written = lame_encode_buffer_ieee_float(
            gfp_, left.data(), channels_ == 2 ? right.data() : left.data(), static_cast<int>(left.size()),
            buffer_.data(), static_cast<int>(buffer_.size()));
        if (written < 0) throw Error(ErrorCode::io, "MP3 encode failed");
        if (written > 0 && !file_.stream().write(reinterpret_cast<const char*>(buffer_.data()),
                                                 static_cast<std::streamsize>(written)))
            throw Error(ErrorCode::io, "MP3 write failed. Check free space and destination access.");
        encoded_ += left.size();
    }

    void finish(std::uint64_t final_frames, std::stop_token stop) override {
        check_audio_stop(stop);
        if (encoded_ != final_frames)
            throw Error(ErrorCode::io, "Encoded frame count does not match MP3 export length");
        if (buffer_.size() < 16384) buffer_.resize(16384);
        const int flushed = lame_encode_flush(gfp_, buffer_.data(), static_cast<int>(buffer_.size()));
        if (flushed < 0) throw Error(ErrorCode::io, "MP3 finalization failed");
        if (flushed > 0 && !file_.stream().write(reinterpret_cast<const char*>(buffer_.data()),
                                                 static_cast<std::streamsize>(flushed)))
            throw Error(ErrorCode::io, "MP3 write failed. Check free space and destination access.");

        // Overwrite LAME's placeholder frame at offset 0 with the final Info/LAME tag carrying exact delay and padding.
        std::vector<unsigned char> tag(4096);
        const std::size_t tag_bytes = lame_get_lametag_frame(gfp_, tag.data(), tag.size());
        if (tag_bytes > tag.size()) {
            tag.resize(tag_bytes);
            if (lame_get_lametag_frame(gfp_, tag.data(), tag.size()) != tag_bytes)
                throw Error(ErrorCode::io, "Cannot finalize MP3 Info header");
        }
        if (tag_bytes > 0) {
            file_.stream().seekp(0, std::ios::beg);
            if (!file_.stream().write(reinterpret_cast<const char*>(tag.data()),
                                      static_cast<std::streamsize>(tag_bytes)))
                throw Error(ErrorCode::io, "Cannot write MP3 Info header");
        }
        cleanup();
        file_.seal_variable();
        check_audio_stop(stop);
    }

    std::uint64_t encoded_frames() const noexcept override { return encoded_; }

private:
    StagedFile& file_;
    unsigned channels_;
    lame_t gfp_{};
    std::vector<unsigned char> buffer_;
    std::uint64_t encoded_{};

    void cleanup() noexcept {
        if (gfp_) {
            lame_close(gfp_);
            gfp_ = nullptr;
        }
    }
};

} // namespace

std::uint64_t estimated_file_bytes(const WaveExportOptions& options, unsigned rate, std::uint64_t frames) {
    const auto channels = options.mono ? 1u : 2u;
    if (options.format == AudioFileFormat::wav) return wave_file_bytes(options.samples, channels, frames, options.loop);
    if (options.format == AudioFileFormat::flac) {
        const auto pcm = std::uint64_t{channels} * sample_bytes(options.samples) * frames;
        return pcm * 6 / 10 + 4096;
    }
    const auto kbps = options.format == AudioFileFormat::mp3
        ? options.bitrate_kbps.value_or(mp3_bitrate_default_kbps)
        : vorbis_approx_kbps(options.quality.value_or(vorbis_quality_default));
    const auto bytes_per_second = std::uint64_t{kbps} * 1000 / 8;
    return (frames / std::max(1u, rate)) * bytes_per_second +
           ((frames % std::max(1u, rate)) * bytes_per_second) / std::max(1u, rate) + 4096;
}

std::uint64_t staging_space_bytes(const WaveExportOptions& options, unsigned rate, std::uint64_t frames) {
    const auto channels = options.mono ? 1u : 2u;
    if (options.format == AudioFileFormat::wav) return wave_file_bytes(options.samples, channels, frames, options.loop);
    if (options.format == AudioFileFormat::flac)
        return std::uint64_t{channels} * sample_bytes(options.samples) * frames + 65536;
    return estimated_file_bytes(options, rate, frames) * 2 + 65536;
}

std::unique_ptr<AudioFileEncoder> make_audio_encoder(StagedFile& file, const WaveExportOptions& options, unsigned rate,
                                                     std::uint64_t max_frames, std::uint64_t dither_stream,
                                                     std::size_t wave_flush_bytes) {
    switch (options.format) {
    case AudioFileFormat::wav:
        return std::make_unique<WaveFileEncoder>(file, options, rate, max_frames, dither_stream, wave_flush_bytes);
    case AudioFileFormat::flac:
        return std::make_unique<FlacFileEncoder>(file, options, rate, dither_stream);
    case AudioFileFormat::ogg:
        return std::make_unique<VorbisFileEncoder>(file, options, rate);
    case AudioFileFormat::mp3:
        return std::make_unique<Mp3FileEncoder>(file, options, rate);
    }
    throw Error(ErrorCode::invalid, "Unsupported export file format");
}

BoundedTailSink::BoundedTailSink(std::unique_ptr<AudioFileEncoder> encoder, std::filesystem::path spill_path,
                                 std::size_t max_mem_frames, unsigned channels)
    : encoder_(std::move(encoder)), spill_path_(std::move(spill_path)),
      max_mem_frames_(std::max<std::size_t>(playback_block, max_mem_frames)), channels_(channels) {
    if (channels_ != 1 && channels_ != 2) throw Error(ErrorCode::invalid, "A tail sink takes one or two channels");
}

BoundedTailSink::~BoundedTailSink() { close_spill(); }

void BoundedTailSink::push(std::span<const float> left, std::span<const float> right, std::uint64_t guaranteed_end,
                           std::stop_token stop) {
    check_audio_stop(stop);
    if (left.empty()) return;
    if (channels_ == 2 && right.size() != left.size())
        throw Error(ErrorCode::invalid, "A stereo tail sink requires equal channel lengths");
    const auto right_part = [&](std::size_t from, std::size_t count) {
        return channels_ == 2 ? right.subspan(from, count) : std::span<const float>{};
    };
    if (held_frames() > 0 && guaranteed_end > flushed_) flush_up_to(guaranteed_end, stop);

    if (held_frames() == 0 && received_ + left.size() <= guaranteed_end) {
        encoder_->write(left, right_part(0, left.size()), stop);
        flushed_ += left.size();
        received_ += left.size();
        return;
    }

    std::size_t offset = 0;
    if (held_frames() == 0 && received_ < guaranteed_end) {
        const auto direct = static_cast<std::size_t>(std::min<std::uint64_t>(left.size(), guaranteed_end - received_));
        encoder_->write(left.subspan(0, direct), right_part(0, direct), stop);
        flushed_ += direct;
        received_ += direct;
        offset = direct;
    }

    if (offset < left.size()) {
        buffer_frames(left.subspan(offset), right_part(offset, left.size() - offset));
        received_ += left.size() - offset;
    }
    if (guaranteed_end > flushed_) flush_up_to(guaranteed_end, stop);
}

void BoundedTailSink::flush_up_to(std::uint64_t target_frame, std::stop_token stop) {
    const auto limit = std::min(target_frame, received_);
    if (limit <= flushed_) return;
    auto need = limit - flushed_;

    while (need > 0 && mem_frames() > 0) {
        check_audio_stop(stop);
        const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>({need, mem_frames(), playback_block}));
        encoder_->write(std::span(mem_left_).subspan(mem_offset_, chunk),
                        channels_ == 2 ? std::span<const float>(mem_right_).subspan(mem_offset_, chunk)
                                       : std::span<const float>{}, stop);
        mem_offset_ += chunk;
        flushed_ += chunk;
        need -= chunk;
        if (mem_offset_ == mem_left_.size()) {
            mem_left_.clear();
            mem_right_.clear();
            mem_offset_ = 0;
        }
    }

    if (need > 0 && spill_frames() > 0) {
        std::array<float, playback_block * 2> interleaved{};
        std::array<float, playback_block> l{}, r{};
        while (need > 0 && spill_frames() > 0) {
            check_audio_stop(stop);
            const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>({need, spill_frames(), playback_block}));
            const auto byte_offset = static_cast<std::streamoff>(spill_read_frames_ * channels_ * sizeof(float));
            spill_.seekg(byte_offset, std::ios::beg);
            if (!spill_.read(reinterpret_cast<char*>(interleaved.data()),
                             static_cast<std::streamsize>(chunk * channels_ * sizeof(float))))
                throw Error(ErrorCode::io, "Cannot read staged tail hold-back audio");
            for (std::size_t i = 0; i < chunk; ++i) {
                l[i] = interleaved[channels_ * i];
                if (channels_ == 2) r[i] = interleaved[2 * i + 1];
            }
            encoder_->write(std::span(l).first(chunk),
                            channels_ == 2 ? std::span<const float>(r).first(chunk) : std::span<const float>{}, stop);
            spill_read_frames_ += chunk;
            flushed_ += chunk;
            need -= chunk;
        }
        if (spill_frames() == 0) close_spill();
    }
}

void BoundedTailSink::finish(std::uint64_t final_frames, std::stop_token stop) {
    flush_up_to(final_frames, stop);
    mem_left_.clear();
    mem_right_.clear();
    mem_offset_ = 0;
    close_spill();
    encoder_->finish(final_frames, stop);
}

void BoundedTailSink::buffer_frames(std::span<const float> left, std::span<const float> right) {
    std::size_t pos = 0;
    if (spill_frames() == 0) {
        // Reclaim consumed prefix if needed so mem_frames() can use the full RAM budget.
        if (mem_offset_ > 0 && mem_left_.size() + left.size() > max_mem_frames_) {
            mem_left_.erase(mem_left_.begin(), mem_left_.begin() + static_cast<std::ptrdiff_t>(mem_offset_));
            if (channels_ == 2) mem_right_.erase(mem_right_.begin(), mem_right_.begin() + static_cast<std::ptrdiff_t>(mem_offset_));
            mem_offset_ = 0;
        }
        const auto room = max_mem_frames_ > mem_frames() ? max_mem_frames_ - static_cast<std::size_t>(mem_frames()) : 0;
        const auto fit = std::min(left.size(), room);
        if (fit > 0) {
            mem_left_.insert(mem_left_.end(), left.begin(), left.begin() + static_cast<std::ptrdiff_t>(fit));
            if (channels_ == 2) mem_right_.insert(mem_right_.end(), right.begin(), right.begin() + static_cast<std::ptrdiff_t>(fit));
            pos = fit;
        }
    }
    if (pos < left.size()) write_spill(left.subspan(pos), right.subspan(pos));
}

void BoundedTailSink::write_spill(std::span<const float> left, std::span<const float> right) {
    if (!spill_.is_open()) {
        spill_.open(spill_path_, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
        if (!spill_) throw Error(ErrorCode::io, "Cannot open staged tail hold-back file");
        spill_write_frames_ = spill_read_frames_ = 0;
    }
    const auto byte_offset = static_cast<std::streamoff>(spill_write_frames_ * channels_ * sizeof(float));
    spill_.seekp(byte_offset, std::ios::beg);
    std::array<float, playback_block * 2> interleaved{};
    std::size_t pos = 0;
    while (pos < left.size()) {
        const auto chunk = std::min<std::size_t>(left.size() - pos, playback_block);
        for (std::size_t i = 0; i < chunk; ++i) {
            interleaved[channels_ * i] = left[pos + i];
            if (channels_ == 2) interleaved[2 * i + 1] = right[pos + i];
        }
        if (!spill_.write(reinterpret_cast<const char*>(interleaved.data()),
                          static_cast<std::streamsize>(chunk * channels_ * sizeof(float))))
            throw Error(ErrorCode::io, "Cannot write staged tail hold-back audio. Check free space.");
        pos += chunk;
        spill_write_frames_ += chunk;
    }
}

void BoundedTailSink::close_spill() noexcept {
    if (spill_.is_open()) spill_.close();
    spill_write_frames_ = spill_read_frames_ = 0;
    if (!spill_path_.empty()) {
        std::error_code ignored;
        std::filesystem::remove(spill_path_, ignored);
    }
}

} // namespace kj
