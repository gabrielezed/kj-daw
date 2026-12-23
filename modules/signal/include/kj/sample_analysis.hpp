#pragma once

#include <kj/foundation.hpp>
#include <kj/frame_range.hpp>

#include <array>
#include <complex>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

// ADR-062: musical analysis of recorded audio, from its samples alone. Audio items, instruments and clients share it.
// It depends only on `foundation`, so a provider can use it too. Never call it from the audio thread.
namespace kj {

inline constexpr unsigned sample_analysis_version = 1;
inline constexpr unsigned sample_analysis_max_seconds = 600;
inline constexpr std::size_t sample_analysis_max_segments = 2048, sample_analysis_max_cuts = 1024;
inline constexpr double sample_notes_lowest_hz = 40, sample_notes_highest_hz = 2100;

// Interleaved audio and the half-open frame range to analyze. Channels are summed to mono.
struct SampleView {
    std::span<const float> interleaved;
    unsigned rate, channels;
    FrameRange range;
};
// Refuses an empty range, one outside the sample and one longer than the limit.
void check_sample_range(FrameRange, std::uint64_t frames, unsigned rate);

// --- Notes: what one voice or instrument plays over time ---

enum class SampleSegmentKind { note, unpitched, silent };

struct SampleSegment {
    SampleSegmentKind kind;
    FrameRange frames;   // In source frames, counted from the start of the sample.
    int note{};          // The remaining fields describe a note: nearest MIDI number at A4 = 440 Hz,
    double cents{};      // its offset from -50 to +50,
    double frequency{};  // the median frequency in Hz
    double confidence{}; // and how periodic the sound is, from 0 to 100 percent.
};

// `single`: one clear pitch most of the time. `unclear`: chords, several voices, noise or percussion, for which no
// notes are reported. A mix that one part dominates can still read as `single`.
enum class SampleTexture { single, unclear, silent };

struct SampleNotes {
    SampleTexture texture;
    double pitched{}; // Percent of the sounding time with one clear pitch.
    double tuning{};  // Common offset of the notes from A4 = 440 Hz in cents, 0 without notes.
    std::vector<SampleSegment> segments; // Contiguous and ordered, covering the range unless truncated or unclear.
    std::size_t total{};                 // Segments found before the limit.
};
SampleNotes detect_sample_notes(const SampleView&, std::stop_token = {});

// --- Key: works on chords and mixes too ---

enum class SampleScale { major, minor };
struct SampleKey {
    int tonic; // 0 is C
    SampleScale scale;
    double score; // How much evidence supports this key, from 0 to 100.
};
// A stretch in one key. A sample that changes key has several.
struct SampleKeySection {
    FrameRange frames;
    SampleKey key;
    bool ambiguous;
};
// Evidence from the whole range: how long each pitch class sounds and, for a melody, where its phrases come to rest.
struct SampleKeys {
    std::array<double, 24> scores{}; // Every key from C: major, then minor.
    double tuning{};                 // Offset from A4 = 440 Hz in cents.
    std::vector<SampleKey> candidates;      // Best first. Empty when the sound has no clear pitch classes.
    bool ambiguous{};                       // The second candidate is about as good as the first.
    std::vector<SampleKeySection> sections; // Contiguous. Empty without candidates.
};
SampleKeys detect_sample_keys(const SampleView&, std::stop_token = {});
std::string sample_key_name(int tonic, SampleScale);

// The smallest transposition within half an octave that best fits a key.
struct SampleTransposition {
    int semitones;
    double cents;           // Brings the sample to A4 = 440 Hz.
    double score, original; // Match with the key after and before transposing, from 0 to 100.
};
std::optional<SampleTransposition> suggest_transposition(const SampleKeys&, int tonic, SampleScale);

// --- Phrases and cuts ---

enum class SampleCutKind { phrase, note };
struct SampleCut {
    std::uint64_t frame;
    SampleCutKind kind; // After a pause, or at an attack or note change inside a phrase.
    double strength;    // From 0 to 100. Every phrase cut is stronger than every note cut.
};
struct SampleCuts {
    std::vector<FrameRange> phrases; // Sound between pauses.
    std::vector<SampleCut> cuts;     // Between the first and the last sound, in order.
    std::size_t total{};             // Cuts found before the limit.
};
inline constexpr double sample_default_pause = 0.15;
// The phrases alone. Fast enough to run inside a transaction.
SampleCuts detect_sample_phrases(const SampleView&, double shortest_pause = sample_default_pause, std::stop_token = {});

// --- Tempo: assumes that it stays constant ---

struct SampleTempo {
    double bpm, confidence;   // From 0 to 100: how regularly attacks repeat at this beat.
    std::uint64_t first_beat; // Source frame of the first beat in the range.
    unsigned beats{};         // Set when the range is a whole number of bars of four beats, as a loop is.
};

// --- Everything at once ---

struct SampleAnalysis {
    FrameRange frames;
    unsigned rate;
    SampleNotes notes;
    SampleKeys keys;
    SampleCuts cuts;
    std::vector<SampleTempo> tempos; // Best first, usually with its half or double. Empty without a regular beat.
};
SampleAnalysis analyze_sample(const SampleView&, std::stop_token = {});
// The JSON object documented in docs/engineering/sample-analysis.md.
void write_sample_analysis(std::ostream&, const SampleAnalysis&);

// In-place transform. The size must be a power of two.
void signal_fft(std::vector<std::complex<double>>&);

} // namespace kj
