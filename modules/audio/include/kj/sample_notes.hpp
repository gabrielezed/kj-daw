#pragma once

#include <kj/analysis.hpp>

#include <cstdint>
#include <iosfwd>
#include <memory>
#include <span>
#include <stop_token>
#include <string_view>
#include <vector>

namespace kj {

// ADR-062: the notes that one voice or instrument plays over time in recorded audio. The analysis works on the
// samples alone, so audio items, instruments and clients share it.
inline constexpr std::string_view sample_notes_algorithm = "sample-notes";
inline constexpr unsigned sample_notes_version = 1;
inline constexpr unsigned sample_notes_max_seconds = 300;
inline constexpr std::size_t sample_notes_max_segments = 2048;
inline constexpr double sample_notes_lowest_hz = 40, sample_notes_highest_hz = 2100;

enum class SampleSegmentKind { note, unpitched, silent };

struct SampleSegment {
    SampleSegmentKind kind;
    FrameRange frames;  // In source frames, counted from the start of the asset.
    int note{};         // The remaining fields describe a note: nearest MIDI number at A4 = 440 Hz,
    double cents{};     // its offset from -50 to +50,
    double frequency{}; // the median frequency in Hz
    double confidence{}; // and how periodic the sound is, from 0 to 100 percent.
};

// `single`: one clear pitch most of the time. `unclear`: chords, several voices, noise or percussion, for which no
// notes are reported. A mix that one part dominates can still read as `single`.
enum class SampleTexture { single, unclear, silent };

struct SampleNotes {
    FrameRange frames;
    unsigned rate;
    SampleTexture texture;
    double pitched{}; // Percent of the sounding time with one clear pitch.
    double tuning{};                 // Common offset of the notes from A4 = 440 Hz in cents, 0 without notes.
    std::vector<SampleSegment> segments; // Contiguous and ordered, covering the range unless truncated or unclear.
    std::size_t total{};                 // Segments found before the limit.
};

// The audio of an asset, or a `missing` error that says why it cannot be analyzed.
std::shared_ptr<const AudioAssetContent> available_asset(const Project&, AudioAssetId);
// Refuses an empty range, one outside the sample and one longer than the limit.
void check_sample_range(FrameRange, std::uint64_t frames, unsigned rate);
// Analyzes a half-open range of interleaved audio, summed to mono. Never call it from the audio thread.
SampleNotes detect_sample_notes(std::span<const float> interleaved, unsigned rate, unsigned channels, FrameRange,
                                std::stop_token = {});
// Writes {"algorithm","version","startFrame","endFrame","sampleRateHz","texture","pitchedPercent","tuningCents","total",
// "truncated","segments":[{"kind","startFrame","endFrame"[,"note","cents","frequencyHz","confidence"]}]}.
void write_sample_notes(std::ostream&, const SampleNotes&);

} // namespace kj
