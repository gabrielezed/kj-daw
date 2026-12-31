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

inline constexpr unsigned sample_analysis_version = 2;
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
    std::array<double, 12> pitch_classes{}; // How long each one sounds, from C, relative to each other.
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

// Drum hits and other sudden sounds at any loudness, in order and at least 30 ms apart, each just before it starts.
// `strength` tells how much one stands out from the sound around it. Fast enough to run inside a transaction.
std::vector<SampleCut> detect_sample_attacks(const SampleView&, std::stop_token = {});

// --- Tempo ---

// What a candidate rests on. `rhythm`: attacks that repeat. `length`: also a range of whole bars, as a loop has. `file`:
// a value written in the file or its name that the audio supports. `voice`: where a voice alone places its notes, a
// weak hint to confirm by ear.
enum class SampleTempoOrigin { rhythm, length, file, voice };
struct SampleTempo {
    double bpm, confidence;   // From 0 to 100: how regularly attacks repeat at this beat.
    std::uint64_t first_beat; // Source frame of the first beat in the range.
    unsigned beats{};         // Set when the range is a whole number of bars, as a loop is.
    std::uint64_t first_bar{}; // Source frame of the first beat that seems to start a bar.
    unsigned beats_per_bar{4}; // 3 also stands for 6/8, counted in quarters.
    SampleTempoOrigin origin{SampleTempoOrigin::rhythm};
    double score{};           // Ranking score that decides candidate order (best first); combines confidence with tempo preference, loop length, beat alignment and file hints.
};
// A tempo that moves. `beats` are source frames, up to `sample_analysis_max_beats`.
struct SamplePulse {
    double slowest, fastest;
    std::vector<std::uint64_t> beats;
};
inline constexpr std::size_t sample_analysis_max_beats = 4096;

// A tempo that someone confirmed. `first_beat` starts bar 1, in frames of the whole sample.
struct SampleGrid {
    double bpm;
    std::uint64_t first_beat;
    unsigned beats_per_bar;
    bool operator==(const SampleGrid&) const = default;
};
struct SamplePosition {
    std::int64_t bar; // The first beat starts bar 1. What comes before it lies in bar 0 and below.
    double beat;      // From 1
};
SamplePosition sample_position(const SampleGrid&, std::uint64_t frame, unsigned rate);

// What is known about a sample besides its audio.
struct SampleContext {
    std::optional<SampleGrid> grid{};
    std::vector<double> hints{};           // BPM written in the file or its name. Used only where the audio agrees.
};
// BPM in a name such as `Loop 92bpm`, and in the `acid` chunk of a WAV file.
std::vector<double> sample_tempo_hints(std::string_view name, std::span<const std::uint8_t> file);

// --- Scales ---

// Every set of seven notes that a major or natural minor scale, one of its modes, or a harmonic minor scale can use.
struct SampleScaleFit {
    int root;             // Of the major or harmonic minor scale with these notes, 0 is C.
    bool harmonic_minor;
    double inside;        // Percent of the sounding time on notes of the scale
    unsigned outside, unused; // Pitch classes heard outside the scale, and in the scale but never heard. Bit 0 is C.
};
unsigned sample_scale_notes(int root, bool harmonic_minor); // Pitch classes, bit 0 is C.
// The scales with these notes, the likeliest first: C major, A minor, D dorian and so on.
std::vector<std::string> sample_scale_names(int root, bool harmonic_minor);
// Best first. Empty without clear pitch classes. Scales that hold much less of the sound than the best are left out.
std::vector<SampleScaleFit> fit_sample_scales(const std::array<double, 12>& pitch_classes);

// --- Key and scale from written timed notes (ADR-140) ---

struct TimedNote {
    double start{}; // Seconds, >= 0, relative to the start of the analyzed range.
    double end{};   // Seconds, > start.
    int pitch{};    // Heard MIDI pitch (A4 = 69).
};

struct NotesKeySection {
    double start{}, end{}; // Seconds relative to the start of the analyzed range.
    SampleKey key;
    bool ambiguous{};
};

struct NotesKeyAnalysis {
    std::array<double, 24> scores{};
    std::vector<SampleKey> candidates;      // Best first (up to 6). Empty without clear notes.
    bool ambiguous{};                       // True when top keys are close, few notes, or key changes split the range.
    std::vector<NotesKeySection> sections;  // Contiguous stretches in one key.
    std::vector<SampleScaleFit> scales;     // Scales that hold the notes, best first.
    std::array<double, 12> pitch_classes{}; // Weighted sounding time per pitch class (0 = C).
};

NotesKeyAnalysis analyze_notes_key(std::span<const TimedNote> notes, double range_end_seconds);

// --- Phrases in music terms, for a reader that does not want every note ---

struct SampleBarNotes {
    std::int64_t bar;                               // 0 without a grid, where the phrase is one entry.
    std::vector<std::pair<int, double>> notes;      // MIDI note and percent of the bar's notes, most first, up to 4.
};
struct SamplePhrase {
    FrameRange frames;
    std::optional<int> lowest{}, highest{};         // MIDI notes, for a single voice
    std::vector<SampleBarNotes> bars{};
};

// --- Everything at once ---

struct SampleAnalysis {
    FrameRange frames;
    unsigned rate;
    SampleNotes notes;
    SampleKeys keys;
    SampleCuts cuts;
    std::vector<SampleTempo> tempos; // Best first, usually with its half or double. Empty without a beat.
    std::optional<SamplePulse> pulse{}; // Set when the tempo changes along the range.
    std::optional<SampleGrid> grid{};   // The confirmed tempo it was analyzed with.
    std::vector<SampleScaleFit> scales{};
};
SampleAnalysis analyze_sample(const SampleView&, const SampleContext&, std::stop_token = {});
SampleAnalysis analyze_sample(const SampleView&, std::stop_token = {});
std::vector<SamplePhrase> summarize_phrases(const SampleAnalysis&);

// The JSON object documented in docs/engineering/sample-analysis.md. `phrases` writes a page of the phrases in music
// terms, and `cuts` writes a page of proposed cuts (including beyond `sample_analysis_max_cuts`); when either is set,
// raw note segments and unpaged phrases are omitted so pages stay small.
struct SamplePage {
    std::size_t offset{}, limit{};
};
inline constexpr std::size_t sample_phrase_page = 128, sample_cut_page = 256;
void write_sample_analysis(std::ostream&, const SampleAnalysis&, std::optional<SamplePage> phrases = {},
                           std::optional<SamplePage> cuts = {});

// In-place transform. The size must be a power of two.
void signal_fft(std::vector<std::complex<double>>&);

} // namespace kj
