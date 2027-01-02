#pragma once

#include "production_render.hpp"

#include <kj/atomic_file.hpp>
#include <kj/wave_export.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <fstream>
#include <limits>
#include <vector>

namespace kj {

inline constexpr std::size_t wave_buffer_bytes = 64 * 1024;

inline unsigned sample_bytes(WaveSamples samples) {
    return samples == WaveSamples::pcm16 ? 2 : samples == WaveSamples::pcm24 ? 3 : 4;
}

inline constexpr std::size_t wave_smpl_chunk_bytes = 68; // One forward loop, from 0 to frames - 1.
inline std::size_t header_bytes(WaveSamples samples, bool loop = false) {
    return (samples == WaveSamples::float32 ? 58 : 44) + (loop ? wave_smpl_chunk_bytes : 0);
}

inline std::uint64_t wave_data_bytes(WaveSamples samples, unsigned channels, std::uint64_t frames, bool loop = false) {
    const auto stride = channels * sample_bytes(samples);
    // The RIFF size also counts a pad byte after an odd data length, which only mono 24-bit could have.
    if (frames > (std::numeric_limits<std::uint32_t>::max() - header_bytes(samples, loop)) / stride)
        throw Error(ErrorCode::limit, "WAV export exceeds the RIFF size limit. Choose a lower rate, fewer bits or a shorter range.");
    return frames * stride;
}

inline std::uint64_t wave_file_bytes(WaveSamples samples, unsigned channels, std::uint64_t frames, bool loop = false) {
    const auto data = wave_data_bytes(samples, channels, frames, loop);
    return data + (data & 1u) + header_bytes(samples, loop); // RIFF pads an odd data chunk, as mono 24-bit can have.
}

inline std::vector<char> wave_header(WaveSamples samples, unsigned rate, unsigned channels, std::uint64_t data_bytes,
                                     bool loop = false, std::uint64_t frames = 0) {
    if (loop && frames == 0) throw Error(ErrorCode::invalid, "A loop WAV needs at least one frame");
    std::vector<char> header;
    header.reserve(header_bytes(samples, loop));
    const auto tag = [&](std::string_view value) { header.insert(header.end(), value.begin(), value.end()); };
    const auto little = [&](std::uint64_t value, unsigned count) {
        for (unsigned index = 0; index < count; ++index)
            header.push_back(static_cast<char>((value >> (index * 8)) & 0xff));
    };
    const auto width = sample_bytes(samples);
    const bool floating = samples == WaveSamples::float32;
    tag("RIFF");
    little(header_bytes(samples, loop) - 8 + data_bytes + (data_bytes & 1u), 4);
    tag("WAVEfmt ");
    little(floating ? 18 : 16, 4);
    little(floating ? 3 : 1, 2);
    little(channels, 2);
    little(rate, 4);
    little(std::uint64_t{rate} * channels * width, 4);
    little(channels * width, 2);
    little(width * 8, 2);
    if (floating) {
        // Formats other than PCM carry an extension size and a frame count.
        little(0, 2);
        tag("fact");
        little(4, 4);
        little(data_bytes / (channels * width), 4);
    }
    if (loop) {
        // The RIFF smpl chunk: one forward loop over the whole file, inclusive end.
        tag("smpl");
        little(60, 4);
        little(0, 4); // manufacturer
        little(0, 4); // product
        little(1'000'000'000u / rate, 4); // sample period in ns
        little(60, 4); // MIDI unity note
        little(0, 4); // MIDI pitch fraction
        little(0, 4); // SMPTE format
        little(0, 4); // SMPTE offset
        little(1, 4); // loop count
        little(0, 4); // sampler data
        little(0, 4); // cue point ID
        little(0, 4); // forward loop
        little(0, 4); // start frame
        little(frames - 1, 4); // inclusive end frame
        little(0, 4); // fraction
        little(0, 4); // infinite play count
    }
    tag("data");
    little(data_bytes, 4);
    return header;
}

// Triangular dither from a fixed seed, so the same settings always give the same file. Files that are added up later need
// different streams, or their noise would add up as one signal.
class Dither {
public:
    explicit Dither(std::uint64_t stream = 0) noexcept : state_(0x9e3779b97f4a7c15ULL ^ (stream * 0xbf58476d1ce4e5b9ULL)) {
        if (!state_) state_ = 1;
    }
    double next() noexcept { return uniform() - uniform(); }

private:
    std::uint64_t state_;
    double uniform() noexcept {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 7;
        state_ ^= state_ << 17;
        return static_cast<double>(state_ >> 11) * 0x1.0p-53;
    }
};

inline std::int32_t quantize_integer_sample(float sample, WaveSamples samples, Dither* dither) noexcept {
    if (samples == WaveSamples::pcm16 && !dither) return static_cast<std::int32_t>(quantize_pcm16(sample));
    const auto scale = samples == WaveSamples::pcm16 ? 32767.0 : 8388607.0;
    const auto value = static_cast<double>(sample) * scale + (dither ? dither->next() : 0.0);
    return static_cast<std::int32_t>(std::lround(std::clamp(value, -scale, scale)));
}

class WaveWriter {
public:
    // `file` must expect wave_file_bytes() of the same frames.
    WaveWriter(StagedFile& file, WaveSamples samples, unsigned rate, unsigned channels, std::uint64_t frames,
               std::size_t flush_bytes = wave_buffer_bytes, bool loop = false)
        : samples_(samples), rate_(rate), channels_(channels), loop_(loop),
          expected_(wave_data_bytes(samples, channels, frames, loop)),
          header_(wave_header(samples, rate, channels, expected_, loop, frames)), file_(file), flush_bytes_(flush_bytes) {
        write(header_);
    }

    void append(std::span<const std::int16_t> pcm, std::stop_token stop) {
        reserve(pcm.size(), 2);
        for (const auto sample : pcm) put(static_cast<std::uint16_t>(sample), 2, stop);
    }

    // Integer formats use the symmetric full scale of PCM16 playback and clamp after dither.
    // A mono writer takes the single channel from `left`; a stereo writer interleaves left and right.
    void append(std::span<const float> left, std::span<const float> right, Dither* dither, std::stop_token stop) {
        const auto width = sample_bytes(samples_);
        reserve(left.size() * channels_, width);
        const auto encode = [&](float sample) {
            if (samples_ == WaveSamples::float32) return put(std::bit_cast<std::uint32_t>(sample), 4, stop);
            put(static_cast<std::uint32_t>(quantize_integer_sample(sample, samples_, dither)), width, stop);
        };
        for (std::size_t i = 0; i < left.size(); ++i) {
            encode(left[i]);
            if (channels_ == 2) encode(right[i]);
        }
    }

    // Keeps only the first frames of what was written, which can be less than announced.
    void shorten(std::uint64_t frames, std::stop_token stop) {
        if (loop_) throw Error(ErrorCode::invalid, "A loop WAV keeps its exact length");
        const auto data = wave_data_bytes(samples_, channels_, frames);
        if (data > received_) throw Error(ErrorCode::io, "Received less audio than the shortened WAV header requires");
        flush(stop);
        expected_ = received_ = data;
        header_ = wave_header(samples_, rate_, channels_, expected_);
        file_.stream().seekp(0);
        write(header_);
        pad_written_ = false;
        write_pad();
        file_.shorten(expected_ + (expected_ & 1u) + header_.size());
    }

    // Completes the file and checks its header. Its owner publishes it.
    void seal(std::stop_token stop = {}) {
        check_received();
        flush(stop);
        write_pad();
        const auto& staged = file_.seal();
        {
            std::ifstream input(staged, std::ios::binary);
            std::vector<char> actual(header_.size());
            if (!input.read(actual.data(), static_cast<std::streamsize>(actual.size())) || actual != header_)
                throw Error(ErrorCode::io, "Cannot validate the staged WAV header");
        }
        check_audio_stop(stop);
    }

private:
    WaveSamples samples_;
    unsigned rate_, channels_;
    std::uint64_t expected_, received_{};
    bool loop_{};
    std::vector<char> header_;
    StagedFile& file_;
    std::array<char, wave_buffer_bytes> buffer_;
    std::size_t flush_bytes_;
    std::size_t used_{};
    bool pad_written_{};

    void check_received() const {
        if (received_ != expected_) throw Error(ErrorCode::io, "Received less audio than the WAV header requires");
    }

    void reserve(std::size_t samples, unsigned width) {
        if (samples > (expected_ - received_) / width)
            throw Error(ErrorCode::io, "Received more audio than the WAV header allows");
        received_ += samples * width;
    }

    void put(std::uint32_t bits, unsigned width, const std::stop_token& stop) {
        for (unsigned index = 0; index < width; ++index) {
            buffer_[used_++] = static_cast<char>((bits >> (index * 8)) & 0xff);
            if (used_ == flush_bytes_) flush(stop);
        }
    }

    void write(std::span<const char> bytes) {
        if (!file_.stream().write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
            throw Error(ErrorCode::io, "WAV write failed. Check free space and destination access.");
    }

    // A RIFF data chunk with an odd length, possible for mono 24-bit, ends with one zero pad byte.
    void write_pad() {
        if (!(expected_ & 1u) || pad_written_) return;
        file_.stream().seekp(static_cast<std::streamoff>(header_.size() + expected_), std::ios::beg);
        const char zero = 0;
        write(std::span(&zero, 1));
        pad_written_ = true;
    }

    void flush(std::stop_token stop) {
        check_audio_stop(stop);
        if (used_) write(std::span(buffer_).first(used_));
        used_ = 0;
    }
};

// One local export runs at a time in this process.
class ExportSlot {
public:
    ExportSlot() { if (active.test_and_set()) throw Error(ErrorCode::conflict, "Another local audio export is running"); }
    ~ExportSlot() { active.clear(); }
    ExportSlot(const ExportSlot&) = delete;
    ExportSlot& operator=(const ExportSlot&) = delete;

private:
    inline static std::atomic_flag active;
};

// Decides where a production export ends, from the last sample that still sounds (ADR-061, ADR-070).
struct TailFollower {
    const ProductionRender& render;
    WaveTail tail;
    bool keeps_tail;
    std::uint64_t rate, frames, longest;
    double threshold;
    std::uint64_t completed{}, sounding_end{}; // Frames written, and the frame after the last sample above the threshold.

    // May shorten render.ring_end to what one WAV file can hold.
    TailFollower(ProductionRender& prepared, const WaveExportOptions& options, const RenderConfig& config)
        : render(prepared), tail(options.tail), keeps_tail(config.tail.value_or(!config.range)), rate(config.sample_rate),
          frames(prepared.end - prepared.start),
          // A trimmed file follows the tail down to its own threshold, another one until 16 bits cannot hold it.
          threshold(std::pow(10.0, (tail == WaveTail::trim ? options.silence_db : wave_silence_min_db) / 20.0)) {
        if (options.format == AudioFileFormat::wav) {
            const auto stride = std::uint64_t{options.mono ? 1u : 2u} * sample_bytes(options.samples);
            const auto most = (std::numeric_limits<std::uint32_t>::max() - header_bytes(options.samples, options.loop)) / stride;
            prepared.ring_end = std::max(prepared.end, std::min(prepared.ring_end, prepared.start + most));
        }
        longest = prepared.ring_end - prepared.start;
    }
    bool ringing() const noexcept { return sounding_end && completed < sounding_end + rate * wave_ring_silence_seconds; }
    // Frames that are already guaranteed to stay in the final file regardless of whether later audio is silent.
    std::uint64_t guaranteed_end() const noexcept {
        const auto hold = rate * wave_trim_hold_ms / 1000;
        const auto sounding_keep = sounding_end ? sounding_end + hold : std::uint64_t{0};
        return tail == WaveTail::trim ? sounding_keep : std::max(frames, sounding_keep);
    }

    struct Ending { std::uint64_t frames, rung, trimmed; bool truncated; };
    Ending finish() const {
        const auto hold = rate * wave_trim_hold_ms / 1000;
        // Without a chosen limit of its own the file is never shorter than the declared tails, as before.
        const auto rung = std::max(frames, std::min(completed, sounding_end + hold));
        const bool truncated = (longest > frames || (keeps_tail && render.plan.effect_tail_truncated)) && completed == longest && ringing();
        if (tail != WaveTail::trim) return {rung, rung - frames, 0, truncated};
        // A silent render has no end to find, so it keeps the length of its range.
        const auto kept = std::min(completed, sounding_end ? sounding_end + hold
                                                           : render.plan.timing.frame(render.ticks.end).value - render.start);
        return {kept, rung - frames, std::max(frames, kept) - kept, truncated};
    }
};

struct AssetBytes { std::uint64_t decoded{}, encoded{}; };

// Throws a limit error when the project holds more audio than one export may keep in memory.
AssetBytes asset_bytes(const Project&);

} // namespace kj
