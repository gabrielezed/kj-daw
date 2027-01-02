#pragma once

#include "wave_writer.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

namespace kj {

// Conservative free-space budget needed to stage one stereo file of `frames` frames.
std::uint64_t staging_space_bytes(const WaveExportOptions& options, unsigned rate, std::uint64_t frames);

// Estimated size of one stereo file without tail, for the Render display.
std::uint64_t estimated_file_bytes(const WaveExportOptions& options, unsigned rate, std::uint64_t frames);

// Common interface for every stereo production export format (ADR-111).
class AudioFileEncoder {
public:
    virtual ~AudioFileEncoder() = default;
    virtual void write(std::span<const float> left, std::span<const float> right, std::stop_token stop) = 0;
    virtual void finish(std::uint64_t final_frames, std::stop_token stop) = 0;
    virtual std::uint64_t encoded_frames() const noexcept = 0;
};

std::unique_ptr<AudioFileEncoder> make_audio_encoder(StagedFile& file, const WaveExportOptions& options, unsigned rate,
                                                     std::uint64_t max_frames, std::uint64_t dither_stream = 0,
                                                     std::size_t wave_flush_bytes = wave_buffer_bytes);

// Holds back float frames after the guaranteed keep point so compressed encoders never encode trimmed
// silence and never encode twice. One channel takes `left` alone; two channels interleave left and right.
// Spills to a temporary file inside the staging directory if a quiet span exceeds the in-memory cap.
class BoundedTailSink {
public:
    BoundedTailSink(std::unique_ptr<AudioFileEncoder> encoder, std::filesystem::path spill_path,
                    std::size_t max_mem_frames, unsigned channels = 2);
    ~BoundedTailSink();
    BoundedTailSink(const BoundedTailSink&) = delete;
    BoundedTailSink& operator=(const BoundedTailSink&) = delete;

    void push(std::span<const float> left, std::span<const float> right, std::uint64_t guaranteed_end,
              std::stop_token stop);
    void flush_up_to(std::uint64_t target_frame, std::stop_token stop);
    void finish(std::uint64_t final_frames, std::stop_token stop);

    std::uint64_t received_frames() const noexcept { return received_; }
    std::uint64_t flushed_frames() const noexcept { return flushed_; }

private:
    std::unique_ptr<AudioFileEncoder> encoder_;
    std::filesystem::path spill_path_;
    std::size_t max_mem_frames_;
    unsigned channels_;
    std::vector<float> mem_left_, mem_right_;
    std::size_t mem_offset_{};
    std::fstream spill_;
    std::uint64_t spill_write_frames_{}, spill_read_frames_{};
    std::uint64_t flushed_{}, received_{};

    std::uint64_t mem_frames() const noexcept { return mem_left_.size() - mem_offset_; }
    std::uint64_t spill_frames() const noexcept { return spill_write_frames_ - spill_read_frames_; }
    std::uint64_t held_frames() const noexcept { return mem_frames() + spill_frames(); }

    void buffer_frames(std::span<const float> left, std::span<const float> right);
    void write_spill(std::span<const float> left, std::span<const float> right);
    void close_spill() noexcept;
};

} // namespace kj
