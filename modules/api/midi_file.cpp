#include <kj/midi_file.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace kj {
namespace {

constexpr std::uint32_t max_vlq_value = 0x0FFFFFFFu;
constexpr std::uint64_t microseconds_per_minute_milli = 60'000'000'000ULL;

class ByteReader {
public:
    explicit ByteReader(std::span<const std::uint8_t> data) noexcept : data_(data) {}

    std::size_t remaining() const noexcept { return data_.size() - pos_; }

    std::uint8_t peek_u8(const char* what) const {
        if (remaining() < 1)
            throw Error(ErrorCode::format, std::string("Unexpected end of MIDI data while reading ") + what);
        return data_[pos_];
    }

    std::uint8_t read_u8(const char* what) {
        const auto value = peek_u8(what);
        ++pos_;
        return value;
    }

    std::uint16_t read_u16_be(const char* what) {
        if (remaining() < 2)
            throw Error(ErrorCode::format, std::string("Unexpected end of MIDI data while reading ") + what);
        const auto hi = static_cast<std::uint16_t>(data_[pos_]);
        const auto lo = static_cast<std::uint16_t>(data_[pos_ + 1]);
        pos_ += 2;
        return static_cast<std::uint16_t>((hi << 8u) | lo);
    }

    std::uint32_t read_u32_be(const char* what) {
        if (remaining() < 4)
            throw Error(ErrorCode::format, std::string("Unexpected end of MIDI data while reading ") + what);
        const auto b0 = static_cast<std::uint32_t>(data_[pos_]);
        const auto b1 = static_cast<std::uint32_t>(data_[pos_ + 1]);
        const auto b2 = static_cast<std::uint32_t>(data_[pos_ + 2]);
        const auto b3 = static_cast<std::uint32_t>(data_[pos_ + 3]);
        pos_ += 4;
        return (b0 << 24u) | (b1 << 16u) | (b2 << 8u) | b3;
    }

    std::span<const std::uint8_t> read_bytes(std::size_t count, const char* what) {
        if (count > remaining())
            throw Error(ErrorCode::format, std::string("Unexpected end of MIDI data while reading ") + what);
        const auto slice = data_.subspan(pos_, count);
        pos_ += count;
        return slice;
    }

    std::uint32_t read_vlq(const char* what) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const auto byte = read_u8(what);
            value = (value << 7u) | static_cast<std::uint32_t>(byte & 0x7Fu);
            if ((byte & 0x80u) == 0) return value;
        }
        throw Error(ErrorCode::format,
                    std::string("MIDI variable-length quantity exceeds 4 bytes while reading ") + what);
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_{};
};

std::uint8_t read_data_byte(ByteReader& reader, const char* what) {
    const auto byte = reader.read_u8(what);
    if ((byte & 0x80u) != 0)
        throw Error(ErrorCode::format, std::string("Invalid MIDI data byte (>= 0x80) while reading ") + what);
    return byte;
}

bool tag_equals(std::span<const std::uint8_t> tag, const char (&expected)[5]) noexcept {
    return tag.size() == 4 && tag[0] == static_cast<std::uint8_t>(expected[0]) &&
           tag[1] == static_cast<std::uint8_t>(expected[1]) &&
           tag[2] == static_cast<std::uint8_t>(expected[2]) &&
           tag[3] == static_cast<std::uint8_t>(expected[3]);
}

Tick convert_smf_tick(std::uint64_t smf_tick, std::uint16_t ppq) {
    const std::uint64_t q = smf_tick / ppq;
    const std::uint64_t r = smf_tick % ppq;
    const std::uint64_t max_q = static_cast<std::uint64_t>(max_tick) / static_cast<std::uint64_t>(ticks_per_quarter) + 1u;
    if (q > max_q)
        throw Error(ErrorCode::limit, "MIDI tick exceeds KJ maximum project tick");
    const std::uint64_t rounded_rem =
        (r * static_cast<std::uint64_t>(ticks_per_quarter) + static_cast<std::uint64_t>(ppq / 2u)) / ppq;
    const std::uint64_t kj_tick = q * static_cast<std::uint64_t>(ticks_per_quarter) + rounded_rem;
    if (kj_tick > static_cast<std::uint64_t>(max_tick))
        throw Error(ErrorCode::limit, "MIDI tick exceeds KJ maximum project tick");
    return Tick{static_cast<std::int64_t>(kj_tick)};
}

unsigned tempo_from_microseconds(std::uint32_t microseconds) {
    if (microseconds == 0)
        throw Error(ErrorCode::invalid, "MIDI tempo microseconds per quarter note must be positive");
    const std::uint64_t milli = (microseconds_per_minute_milli + microseconds / 2u) / microseconds;
    if (milli < min_tempo || milli > max_tempo) {
        throw Error(ErrorCode::invalid,
                    "MIDI tempo (" + std::to_string(microseconds) +
                        " us/quarter) is outside KJ supported range of 10 to 999 BPM");
    }
    return static_cast<unsigned>(milli);
}

std::uint32_t microseconds_from_tempo(unsigned milli_bpm) {
    if (milli_bpm < min_tempo || milli_bpm > max_tempo)
        throw Error(ErrorCode::invalid, "Tempo out of KJ range");
    std::uint64_t us = (microseconds_per_minute_milli + milli_bpm / 2u) / milli_bpm;
    // At the 999 BPM boundary, rounding 60060.06 us down to 60060 us maps back to 999.001 BPM (> 999 BPM).
    while (us > 0 && (microseconds_per_minute_milli + us / 2u) / us > max_tempo) ++us;
    return static_cast<std::uint32_t>(us);
}

// Sanitizes arbitrary SMF track name bytes into a string guaranteed to satisfy kj::valid_name().
std::string sanitize_name(std::string_view raw, std::string fallback) {
    std::string cleaned;
    cleaned.reserve(std::min<std::size_t>(raw.size(), 160u));
    for (std::size_t offset = 0; offset < raw.size();) {
        const auto first = static_cast<unsigned char>(raw[offset]);
        if (first < 0x20 || first == 0x7f) {
            ++offset;
            continue;
        }
        if (first < 0x80) {
            if (cleaned.size() + 1 > 160u) break;
            cleaned.push_back(static_cast<char>(first));
            ++offset;
            continue;
        }
        const unsigned width = first < 0xe0 ? 2u : first < 0xf0 ? 3u : 4u;
        if (first < 0xc2 || first > 0xf4 || width > raw.size() - offset) {
            ++offset;
            continue;
        }
        unsigned point = first & (0x7fu >> width);
        bool valid_seq = true;
        for (unsigned i = 1; i < width; ++i) {
            const auto next = static_cast<unsigned char>(raw[offset + i]);
            if ((next & 0xc0u) != 0x80u) {
                valid_seq = false;
                break;
            }
            point = (point << 6u) | (next & 0x3fu);
        }
        if (!valid_seq || point < (width == 2u ? 0x80u : width == 3u ? 0x800u : 0x10000u) ||
            point > 0x10ffffu || (point >= 0xd800u && point <= 0xdfffu) ||
            (point >= 0x80u && point <= 0x9fu)) {
            ++offset;
            continue;
        }
        if (cleaned.size() + width > 160u) break;
        cleaned.append(raw.substr(offset, width));
        offset += width;
    }
    if (valid_name(cleaned)) return cleaned;
    return fallback;
}

struct ActiveNote {
    Tick start;
    unsigned velocity{};
};

struct RawTempo {
    Tick start;
    std::size_t track_index{};
    std::size_t seq{};
    unsigned milli_bpm{};
};

struct RawMeter {
    Tick start;
    std::size_t track_index{};
    std::size_t seq{};
    Meter meter{};
};

struct RawControl {
    std::int64_t tick{};
    int value{};
};
using RawControls = std::map<unsigned, std::vector<RawControl>>;

// Controllers that switch or select. Their values never glide.
constexpr bool stepped_control(unsigned control) {
    return control == 0 || control == 6 || control == 32 || control == 38 || (control >= 64 && control <= 69) ||
           (control >= 96 && control <= 101);
}

// The value a MIDI device starts from, when the standard gives one.
constexpr std::optional<int> resting_value(unsigned control) {
    if (control == control_pitch_bend || control == control_pressure || control == 1 || (control >= 64 && control <= 69)) return 0;
    if (control == 11) return 127;
    return {};
}

// A MIDI control holds its value until the next event. Events closer than this are samples of one movement, so a line
// joins them; a longer wait holds the value and then steps.
constexpr std::int64_t control_glide = ticks_per_quarter / 16;

// The lane that a run of events in file order draws over a source. Nothing is returned when it never leaves rest.
std::optional<ControlLane> control_lane(unsigned control, const std::vector<RawControl>& events, std::int64_t length) {
    ControlLane lane{control, {}};
    auto& points = lane.points;
    const auto rest = resting_value(control);
    if (rest && !events.empty() && events.front().tick > 0) points.push_back({{0}, *rest});
    for (const auto& event : events) {
        if (event.tick >= length) break;
        if (points.empty()) {
            points.push_back({{event.tick}, event.value});
            continue;
        }
        const auto previous = points.back();
        if (previous.at.value == event.tick) {
            points.back().value = event.value;
            continue;
        }
        const auto wait = event.tick - previous.at.value;
        if (previous.value != event.value && wait > 1 && (stepped_control(control) || wait > control_glide))
            points.push_back({{event.tick - 1}, previous.value});
        points.push_back({{event.tick}, event.value});
    }
    // Drop the middle of level runs.
    std::vector<AutomationPoint> kept;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const bool level = !kept.empty() && kept.back().value == points[i].value;
        if (level && (i + 1 == points.size() || points[i + 1].value == points[i].value)) continue;
        kept.push_back(points[i]);
    }
    points = std::move(kept);
    if (points.empty() || (rest && points.size() == 1 && points.front().value == *rest)) return {};
    return lane;
}

void sort_notes(std::vector<NoteData>& notes) {
    std::ranges::sort(notes, [](const NoteData& a, const NoteData& b) {
        return std::tie(a.start.value, a.pitch, a.duration.value, a.velocity) <
               std::tie(b.start.value, b.pitch, b.duration.value, b.velocity);
    });
}

Tick compute_track_length(const std::vector<NoteData>& notes) {
    std::int64_t end = 0;
    for (const auto& note : notes)
        end = std::max(end, note.start.value + note.duration.value);
    return Tick{end};
}

std::size_t count_project_entities(const Project& project) noexcept {
    std::size_t total = 0;
    for (const auto& source : project.sources) total += source.notes.size();
    total += project.groups.size();
    for (const auto& group : project.groups) total += group.inserts.size();
    total += project.master_inserts.size();
    total += project.tracks.size();
    for (const auto& track : project.tracks) {
        total += track.regions.size();
        total += track.inserts.size();
        total += track.clips.size();
    }
    total += project.patterns.size();
    for (const auto& pattern : project.patterns) total += pattern.lanes.size();
    total += project.pattern_placements.size();
    return total;
}

void write_u16_be(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void write_u32_be(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void write_vlq(std::vector<std::uint8_t>& out, std::uint64_t value) {
    if (value > max_vlq_value)
        throw Error(ErrorCode::limit, "MIDI delta time or length exceeds 28-bit SMF VLQ limit");
    std::array<std::uint8_t, 4> encoded{};
    std::size_t count = 0;
    encoded[count++] = static_cast<std::uint8_t>(value & 0x7Fu);
    value >>= 7u;
    while (value > 0) {
        encoded[count++] = static_cast<std::uint8_t>((value & 0x7Fu) | 0x80u);
        value >>= 7u;
    }
    while (count-- > 0) out.push_back(encoded[count]);
}

void append_chunk(std::vector<std::uint8_t>& out, const char (&tag)[5], const std::vector<std::uint8_t>& payload) {
    if (payload.size() > std::numeric_limits<std::uint32_t>::max())
        throw Error(ErrorCode::limit, "MIDI track chunk exceeds 32-bit length limit");
    for (std::size_t i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(tag[i]));
    write_u32_be(out, static_cast<std::uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
}

void write_track_name_meta(std::vector<std::uint8_t>& track_bytes, std::string_view name) {
    write_vlq(track_bytes, 0);
    track_bytes.push_back(0xFFu);
    track_bytes.push_back(0x03u);
    write_vlq(track_bytes, name.size());
    for (const char ch : name) track_bytes.push_back(static_cast<std::uint8_t>(ch));
}

void write_end_of_track(std::vector<std::uint8_t>& track_bytes) {
    write_vlq(track_bytes, 0);
    track_bytes.push_back(0xFFu);
    track_bytes.push_back(0x2Fu);
    track_bytes.push_back(0x00u);
}

std::uint8_t denominator_power(unsigned denominator) {
    switch (denominator) {
        case 1: return 0;
        case 2: return 1;
        case 4: return 2;
        case 8: return 3;
        case 16: return 4;
        case 32: return 5;
        default: throw Error(ErrorCode::invalid, "Unsupported meter denominator for MIDI export");
    }
}

void commit_commands(Session& session, std::vector<Command>& commands, std::size_t& commits) {
    if (commands.empty()) return;
    for (std::size_t offset = 0; offset < commands.size();) {
        const auto count = std::min<std::size_t>(max_batch, commands.size() - offset);
        const auto base = session.snapshot().revision;
        const auto res = session.commit(base, std::span<const Command>(commands).subspan(offset, count), max_bulk_notes);
        if (res.state.revision != base) ++commits;
        offset += count;
    }
    commands.clear();
}

} // namespace

ParsedMidiFile parse_midi_file(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > midi_max_file_bytes)
        throw Error(ErrorCode::limit,
                    "MIDI file size exceeds limit of " + std::to_string(midi_max_file_bytes) + " bytes");

    ByteReader reader(bytes);
    const auto header_tag = reader.read_bytes(4, "MThd chunk header");
    if (!tag_equals(header_tag, "MThd"))
        throw Error(ErrorCode::format, "Not a Standard MIDI File: missing MThd header");
    const auto header_len = reader.read_u32_be("MThd length");
    if (header_len < 6u || header_len > reader.remaining())
        throw Error(ErrorCode::format, "Invalid MThd header length");

    ByteReader header(reader.read_bytes(header_len, "MThd body"));
    const auto format = header.read_u16_be("MIDI format");
    const auto ntrks = header.read_u16_be("MIDI track count");
    const auto division = header.read_u16_be("MIDI time division");

    if (format == 2u)
        throw Error(ErrorCode::format, "Standard MIDI File format 2 is not supported; use format 0 or 1");
    if (format > 1u)
        throw Error(ErrorCode::format, "Unsupported Standard MIDI File format " + std::to_string(format));
    if ((division & 0x8000u) != 0u)
        throw Error(ErrorCode::format, "SMPTE time division is not supported; use ticks per quarter note (PPQ)");
    if (division == 0u)
        throw Error(ErrorCode::format, "MIDI ticks per quarter note (PPQ) must be positive");
    if (ntrks == 0u)
        throw Error(ErrorCode::format, "Standard MIDI File contains no tracks");
    if (format == 0u && ntrks != 1u)
        throw Error(ErrorCode::format, "Standard MIDI File format 0 must contain exactly one track");
    if (ntrks > midi_max_tracks)
        throw Error(ErrorCode::limit,
                    "MIDI track count " + std::to_string(ntrks) + " exceeds limit of " + std::to_string(midi_max_tracks));

    ParsedMidiFile result{};
    result.format = format;
    result.ppq = division;

    std::vector<RawTempo> raw_tempos;
    std::vector<RawMeter> raw_meters;
    std::size_t total_events = 0;
    std::size_t total_notes = 0;
    std::size_t timing_seq = 0;

    const std::size_t max_chunks = midi_max_tracks * 2u + 64u;
    std::size_t chunks_seen = 0;
    std::size_t tracks_read = 0;

    while (tracks_read < ntrks) {
        if (++chunks_seen > max_chunks)
            throw Error(ErrorCode::limit, "MIDI chunk count limit exceeded");
        if (reader.remaining() < 8u)
            throw Error(ErrorCode::format, "Unexpected end of MIDI file before expected MTrk chunk");

        const auto chunk_tag = reader.read_bytes(4, "chunk tag");
        const auto chunk_len = reader.read_u32_be("chunk length");
        if (chunk_len > reader.remaining())
            throw Error(ErrorCode::format, "MIDI chunk length exceeds remaining file size");
        const auto chunk_bytes = reader.read_bytes(chunk_len, "chunk body");

        if (!tag_equals(chunk_tag, "MTrk")) continue;

        const std::size_t track_index = tracks_read++;
        ByteReader tr(chunk_bytes);
        std::uint64_t smf_tick = 0;
        std::uint8_t running_status = 0;
        bool ended = false;
        std::string raw_track_name;

        // Key = (channel << 7) | pitch. FIFO queue handles overlapping same-pitch notes cleanly.
        std::map<std::uint16_t, std::deque<ActiveNote>> active;
        std::array<std::vector<NoteData>, 16> format0_channel_notes;
        std::vector<NoteData> format1_track_notes;
        std::array<RawControls, 16> channel_controls; // Format 1 keeps every channel of a track in the first one.

        const auto keep_control = [&](unsigned channel, unsigned control, int value, Tick at) {
            channel_controls[format == 0u ? channel : 0u][control].push_back({at.value, value});
        };
        // Moves the controls of one KJ track into its data. Those past the last note have nothing to shape.
        const auto take_controls = [&](MidiTrackData& track, RawControls& raw) {
            for (const auto& [control, events] : raw) {
                const auto kept = static_cast<std::size_t>(std::ranges::count_if(events, [&](const RawControl& event) {
                    return event.tick < track.length.value;
                }));
                result.controls += kept;
                auto& dropped = control == control_pitch_bend ? result.dropped.pitch_bend
                    : control == control_pressure ? result.dropped.aftertouch : result.dropped.controllers;
                dropped += events.size() - kept;
                if (kept)
                    if (auto lane = control_lane(control, events, track.length.value)) track.controls.push_back(std::move(*lane));
            }
            raw.clear();
        };

        const auto close_note = [&](unsigned channel, unsigned pitch, Tick end_tick, bool unterminated) {
            const auto key = static_cast<std::uint16_t>((channel << 7u) | pitch);
            const auto it = active.find(key);
            if (it == active.end() || it->second.empty()) return;
            const auto opened = it->second.front();
            it->second.pop_front();
            std::int64_t duration = end_tick.value - opened.start.value;
            if (unterminated) {
                ++result.unterminated_notes_closed;
                if (duration <= 0) duration = 1;
            } else if (duration <= 0) {
                duration = 1;
                ++result.zero_length_notes_clamped;
            }
            if (opened.start.value > max_tick - duration)
                throw Error(ErrorCode::limit, "MIDI note end exceeds KJ maximum project tick");
            if (++total_notes > max_entities)
                throw Error(ErrorCode::limit, "MIDI note count exceeds KJ project entity limit");
            const NoteData note{opened.start, Tick{duration}, pitch, opened.velocity};
            if (format == 0u) format0_channel_notes[channel].push_back(note);
            else format1_track_notes.push_back(note);
        };

        while (tr.remaining() > 0) {
            if (++total_events > midi_max_events)
                throw Error(ErrorCode::limit,
                            "MIDI event count exceeds limit of " + std::to_string(midi_max_events));

            const auto delta = tr.read_vlq("event delta time");
            if (smf_tick > std::numeric_limits<std::uint64_t>::max() - delta)
                throw Error(ErrorCode::limit, "MIDI tick overflow");
            smf_tick += delta;
            const auto kj_tick = convert_smf_tick(smf_tick, division);

            const auto next = tr.peek_u8("event status");
            std::uint8_t status = 0;
            if ((next & 0x80u) == 0u) {
                if (running_status == 0u)
                    throw Error(ErrorCode::format, "MIDI data byte encountered without active running status");
                status = running_status;
            } else {
                status = tr.read_u8("event status");
                if (status < 0xF0u) running_status = status;
                else running_status = 0u;
            }

            if (status == 0xFFu) {
                const auto meta_type = tr.read_u8("meta event type");
                const auto meta_len = tr.read_vlq("meta event length");
                const auto meta_data = tr.read_bytes(meta_len, "meta event payload");
                switch (meta_type) {
                    case 0x2Fu: {
                        if (meta_len != 0u)
                            throw Error(ErrorCode::format, "End of Track meta event must have zero length");
                        for (auto& [key, queue] : active) {
                            const unsigned ch = static_cast<unsigned>((key >> 7u) & 0x0Fu);
                            const unsigned pitch = static_cast<unsigned>(key & 0x7Fu);
                            while (!queue.empty()) close_note(ch, pitch, kj_tick, true);
                        }
                        ended = true;
                        if (tr.remaining() != 0u)
                            throw Error(ErrorCode::format, "Unexpected trailing bytes after End of Track meta event");
                    }
                    break;
                    case 0x03u: {
                        if (raw_track_name.empty() && !meta_data.empty()) {
                            raw_track_name.assign(reinterpret_cast<const char*>(meta_data.data()), meta_data.size());
                        }
                    }
                    break;
                    case 0x51u: {
                        if (meta_len != 3u)
                            throw Error(ErrorCode::format, "Set Tempo meta event must have length 3");
                        const std::uint32_t us =
                            (static_cast<std::uint32_t>(meta_data[0]) << 16u) |
                            (static_cast<std::uint32_t>(meta_data[1]) << 8u) |
                            static_cast<std::uint32_t>(meta_data[2]);
                        raw_tempos.push_back({kj_tick, track_index, timing_seq++, tempo_from_microseconds(us)});
                    }
                    break;
                    case 0x58u: {
                        if (meta_len != 4u)
                            throw Error(ErrorCode::format, "Time Signature meta event must have length 4");
                        const unsigned num = meta_data[0];
                        const unsigned dd = meta_data[1];
                        if (num < 1u || num > 32u) {
                            throw Error(ErrorCode::invalid,
                                        "MIDI time signature numerator " + std::to_string(num) +
                                            " is outside KJ supported range 1 to 32");
                        }
                        if (dd > 5u) {
                            throw Error(ErrorCode::invalid,
                                        "MIDI time signature denominator 2^" + std::to_string(dd) +
                                            " is outside KJ supported range 1 to 32");
                        }
                        raw_meters.push_back({kj_tick, track_index, timing_seq++, Meter{num, 1u << dd}});
                    }
                    break;
                    default: {
                        ++result.dropped.other_meta;
                    }
                    break;
                }
                if (ended) break;
            } else if (status == 0xF0u || status == 0xF7u) {
                const auto sysex_len = tr.read_vlq("SysEx length");
                (void)tr.read_bytes(sysex_len, "SysEx payload");
                ++result.dropped.sysex;
            } else if (status >= 0xF0u) {
                throw Error(ErrorCode::format,
                            "Unexpected system status byte 0x" + std::to_string(static_cast<unsigned>(status)));
            } else {
                const unsigned kind = static_cast<unsigned>(status & 0xF0u);
                const unsigned channel = static_cast<unsigned>(status & 0x0Fu);
                switch (kind) {
                    case 0x80u: {
                        const unsigned pitch = read_data_byte(tr, "Note Off pitch");
                        (void)read_data_byte(tr, "Note Off velocity");
                        close_note(channel, pitch, kj_tick, false);
                    }
                    break;
                    case 0x90u: {
                        const unsigned pitch = read_data_byte(tr, "Note On pitch");
                        const unsigned velocity = read_data_byte(tr, "Note On velocity");
                        if (velocity == 0u) {
                            close_note(channel, pitch, kj_tick, false);
                        } else {
                            const auto key = static_cast<std::uint16_t>((channel << 7u) | pitch);
                            active[key].push_back({kj_tick, velocity});
                        }
                    }
                    break;
                    case 0xA0u: {
                        (void)read_data_byte(tr, "Poly Aftertouch key");
                        (void)read_data_byte(tr, "Poly Aftertouch pressure");
                        ++result.dropped.aftertouch;
                    }
                    break;
                    case 0xB0u: {
                        const unsigned controller = read_data_byte(tr, "Control Change controller");
                        const int value = read_data_byte(tr, "Control Change value");
                        if (controller > max_controller) ++result.dropped.controllers; // Channel mode messages.
                        else keep_control(channel, controller, value, kj_tick);
                    }
                    break;
                    case 0xC0u: {
                        (void)read_data_byte(tr, "Program Change program");
                        ++result.dropped.program_changes;
                    }
                    break;
                    case 0xD0u: {
                        const int value = read_data_byte(tr, "Channel Pressure value");
                        keep_control(channel, control_pressure, value, kj_tick);
                    }
                    break;
                    case 0xE0u: {
                        const int low = read_data_byte(tr, "Pitch Bend LSB");
                        const int high = read_data_byte(tr, "Pitch Bend MSB");
                        keep_control(channel, control_pitch_bend, (high << 7) + low - pitch_bend_limit, kj_tick);
                    }
                    break;
                    default: {
                        throw Error(ErrorCode::format, "Unknown MIDI channel status");
                    }
                    break;
                }
            }
        }

        if (!ended)
            throw Error(ErrorCode::format, "MIDI track ended without End of Track meta event");

        if (format == 0u) {
            std::size_t non_empty_channels = 0;
            for (const auto& notes : format0_channel_notes)
                if (!notes.empty()) ++non_empty_channels;
            const std::string base_name = sanitize_name(raw_track_name, {});
            for (unsigned ch = 0; ch < 16u; ++ch) {
                auto& notes = format0_channel_notes[ch];
                if (notes.empty()) continue;
                sort_notes(notes);
                const std::string fallback = "MIDI Ch " + std::to_string(ch + 1u);
                std::string track_name = fallback;
                if (!base_name.empty()) {
                    track_name = non_empty_channels == 1u
                                     ? base_name
                                     : sanitize_name(base_name + " Ch " + std::to_string(ch + 1u), fallback);
                }
                const auto length = compute_track_length(notes);
                result.tracks.push_back({std::move(track_name), length, std::move(notes)});
                take_controls(result.tracks.back(), channel_controls[ch]);
            }
        } else if (!format1_track_notes.empty()) {
            sort_notes(format1_track_notes);
            const std::string fallback = "Track " + std::to_string(track_index + 1u);
            auto track_name = sanitize_name(raw_track_name, fallback);
            const auto length = compute_track_length(format1_track_notes);
            result.tracks.push_back({std::move(track_name), length, std::move(format1_track_notes)});
            take_controls(result.tracks.back(), channel_controls[0]);
        }
        // Controls of a channel without notes have no source to live in.
        MidiTrackData silent;
        for (auto& raw : channel_controls) take_controls(silent, raw);
    }

    // Consolidate tempo events: ascending tick, last event wins on equal ticks.
    if (!raw_tempos.empty()) {
        std::ranges::sort(raw_tempos, [](const RawTempo& a, const RawTempo& b) {
            return std::tie(a.start.value, a.track_index, a.seq) < std::tie(b.start.value, b.track_index, b.seq);
        });
        for (const auto& entry : raw_tempos) {
            if (!result.tempos.empty() && result.tempos.back().start == entry.start) {
                result.tempos.back().milli_bpm = entry.milli_bpm;
            } else {
                result.tempos.push_back({entry.start, entry.milli_bpm});
            }
        }
        const std::size_t total_tempo_points =
            result.tempos.size() + (result.tempos.front().start.value > 0 ? 1u : 0u);
        if (total_tempo_points > max_timing_points)
            throw Error(ErrorCode::limit, "MIDI tempo point count exceeds KJ timing point limit");
    }

    // Consolidate meter events: ascending tick, last event wins on equal ticks, and verify bar alignment.
    if (!raw_meters.empty()) {
        std::ranges::sort(raw_meters, [](const RawMeter& a, const RawMeter& b) {
            return std::tie(a.start.value, a.track_index, a.seq) < std::tie(b.start.value, b.track_index, b.seq);
        });
        for (const auto& entry : raw_meters) {
            if (!result.meters.empty() && result.meters.back().start == entry.start) {
                result.meters.back().meter = entry.meter;
            } else {
                result.meters.push_back({entry.start, entry.meter});
            }
        }
        std::vector<MeterPoint> check_meters;
        std::uint64_t next_id = 1;
        if (result.meters.front().start.value > 0)
            check_meters.push_back({{next_id++}, Tick{0}, Meter{4, 4}});
        for (const auto& m : result.meters)
            check_meters.push_back({{next_id++}, m.start, m.meter});
        validate_meter_map(check_meters);
    }

    return result;
}

MidiImportReport import_midi_file(Session& session, std::span<const std::uint8_t> bytes) {
    const auto parsed = parse_midi_file(bytes);

    // Pre-validate capacity against the current snapshot so failures happen before any commit.
    const auto initial_project = session.snapshot().project;
    std::size_t total_notes = 0;
    for (const auto& track : parsed.tracks) total_notes += track.notes.size();

    const std::size_t added_entities = parsed.tracks.size() * 2u + total_notes;
    if (count_project_entities(*initial_project) + added_entities > max_entities ||
        initial_project->sources.size() + parsed.tracks.size() > max_entities) {
        throw Error(ErrorCode::limit, "Importing MIDI file would exceed KJ project entity limit");
    }

    std::size_t control_points = 0;
    for (const auto& source : initial_project->sources)
        for (const auto& lane : source.controls) control_points += lane.points.size();
    for (const auto& track : parsed.tracks)
        for (const auto& lane : track.controls) control_points += lane.points.size();
    if (control_points > max_control_points)
        throw Error(ErrorCode::limit, "Importing MIDI file would exceed the limit of MIDI control points");

    std::size_t commits = 0;
    std::vector<Command> batch;

    // 1. Tempo map updates (if the MIDI file specified any tempo events).
    if (!parsed.tempos.empty()) {
        const auto current = session.snapshot().project;
        for (const auto& pt : current->tempos)
            if (pt.start.value > 0) batch.emplace_back(RemoveTempoPoint{pt.id});
        commit_commands(session, batch, commits);

        const auto initial_tempo_id = current->tempos.front().id;
        const unsigned tick0_tempo =
            parsed.tempos.front().start.value == 0 ? parsed.tempos.front().milli_bpm : 120'000u;
        if (current->tempos.front().ramp) batch.emplace_back(SetTempoRamp{initial_tempo_id, false});
        if (current->tempos.front().milli_bpm != tick0_tempo)
            batch.emplace_back(EditTempoPoint{initial_tempo_id, tick0_tempo});
        for (const auto& pt : parsed.tempos)
            if (pt.start.value > 0) batch.emplace_back(AddTempoPoint{pt.start, pt.milli_bpm});
        commit_commands(session, batch, commits);
    }

    // 2. Meter map updates (if the MIDI file specified any meter events).
    if (!parsed.meters.empty()) {
        const auto current = session.snapshot().project;
        for (const auto& pt : current->meters)
            if (pt.start.value > 0) batch.emplace_back(RemoveMeterPoint{pt.id});
        commit_commands(session, batch, commits);

        const auto initial_meter_id = current->meters.front().id;
        const Meter tick0_meter =
            parsed.meters.front().start.value == 0 ? parsed.meters.front().meter : Meter{4, 4};
        if (current->meters.front().meter != tick0_meter)
            batch.emplace_back(EditMeterPoint{initial_meter_id, tick0_meter});
        for (const auto& pt : parsed.meters)
            if (pt.start.value > 0) batch.emplace_back(AddMeterPoint{pt.start, pt.meter});
        commit_commands(session, batch, commits);
    }

    // 3. Create one track, one source and one clip placement per imported SMF track/channel.
    if (!parsed.tracks.empty()) {
        batch.reserve(parsed.tracks.size());
        for (const auto& track : parsed.tracks) batch.emplace_back(AddTrack{track.name});
        const auto base_tracks = session.snapshot().revision;
        const auto track_res = session.commit(base_tracks, batch, max_bulk_notes);
        if (track_res.state.revision != base_tracks) ++commits;
        batch.clear();

        batch.reserve(parsed.tracks.size());
        for (std::size_t i = 0; i < parsed.tracks.size(); ++i) {
            const TrackId track_id{track_res.created.at(i)};
            batch.emplace_back(AddClip{track_id, parsed.tracks[i].name, Tick{0}, parsed.tracks[i].length});
        }
        const auto base_clips = session.snapshot().revision;
        const auto clip_res = session.commit(base_clips, batch, max_bulk_notes);
        if (clip_res.state.revision != base_clips) ++commits;
        batch.clear();

        // 4. Populate notes using AddSourceNotes, keeping each commit <= max_bulk_notes (8,192).
        std::size_t pending_notes = 0;
        const auto flush_notes = [&]() {
            if (batch.empty()) return;
            const auto base = session.snapshot().revision;
            const auto res = session.commit(base, batch, max_bulk_notes);
            if (res.state.revision != base) ++commits;
            batch.clear();
            pending_notes = 0;
        };

        for (std::size_t i = 0; i < parsed.tracks.size(); ++i) {
            const SourceId source_id = clip_res.created_sources.at(i);
            const auto& notes = parsed.tracks[i].notes;
            for (std::size_t offset = 0; offset < notes.size();) {
                const std::size_t remaining = notes.size() - offset;
                if (pending_notes == max_bulk_notes || batch.size() == max_batch) flush_notes();
                const std::size_t room = max_bulk_notes - pending_notes;
                const std::size_t chunk_size = std::min(remaining, room);
                std::vector<NoteData> chunk(notes.begin() + static_cast<std::ptrdiff_t>(offset),
                                            notes.begin() + static_cast<std::ptrdiff_t>(offset + chunk_size));
                batch.emplace_back(AddSourceNotes{source_id, std::move(chunk)});
                pending_notes += chunk_size;
                offset += chunk_size;
            }
        }
        flush_notes();

        // 5. The controls of each source, one lane per command.
        for (std::size_t i = 0; i < parsed.tracks.size(); ++i)
            for (const auto& lane : parsed.tracks[i].controls)
                batch.emplace_back(SetSourceControl{clip_res.created_sources.at(i), lane.control, lane.points});
        commit_commands(session, batch, commits);
    }

    return MidiImportReport{
        parsed.format,
        parsed.ppq,
        parsed.tracks.size(),
        total_notes,
        parsed.controls,
        parsed.tempos.size(),
        parsed.meters.size(),
        commits,
        parsed.zero_length_notes_clamped,
        parsed.unterminated_notes_closed,
        parsed.dropped,
    };
}

std::vector<std::uint8_t> write_midi_file(const Project& project) {
    validate(project);

    // Refuse continuous tempo ramps: SMF has no continuous tempo ramp equivalent (ADR-050).
    for (std::size_t i = 0; i + 1 < project.tempos.size(); ++i) {
        if (project.tempos[i].ramp && project.tempos[i].milli_bpm != project.tempos[i + 1].milli_bpm) {
            throw Error(ErrorCode::invalid,
                        "Cannot export continuous tempo ramp at tick " +
                            std::to_string(project.tempos[i].start.value) +
                            " to Standard MIDI File (ADR-050)");
        }
    }

    const std::size_t total_tracks = 1u + project.tracks.size();
    if (total_tracks > std::numeric_limits<std::uint16_t>::max())
        throw Error(ErrorCode::limit, "Project track count exceeds Standard MIDI File 16-bit track limit");

    std::vector<std::uint8_t> file;
    // Header chunk: Format 1, 1 + tracks, 960 PPQ.
    std::vector<std::uint8_t> header;
    header.reserve(6);
    write_u16_be(header, 1u);
    write_u16_be(header, static_cast<std::uint16_t>(total_tracks));
    write_u16_be(header, static_cast<std::uint16_t>(ticks_per_quarter));
    append_chunk(file, "MThd", header);

    // Track 0: Conductor track (project name, time signatures, stepped tempos).
    struct ConductorEvent {
        std::int64_t tick{};
        unsigned kind{}; // 0 = meter, 1 = tempo
        Meter meter{};
        unsigned milli_bpm{};
    };
    std::vector<ConductorEvent> conductor_events;
    conductor_events.reserve(project.tempos.size() + project.meters.size());
    for (const auto& m : project.meters) conductor_events.push_back({m.start.value, 0u, m.meter, 0u});
    for (const auto& t : project.tempos) conductor_events.push_back({t.start.value, 1u, {}, t.milli_bpm});
    std::ranges::sort(conductor_events, [](const ConductorEvent& a, const ConductorEvent& b) {
        return std::tie(a.tick, a.kind) < std::tie(b.tick, b.kind);
    });

    std::vector<std::uint8_t> conductor;
    write_track_name_meta(conductor, project.name);
    std::int64_t last_tick = 0;
    for (const auto& ev : conductor_events) {
        write_vlq(conductor, static_cast<std::uint64_t>(ev.tick - last_tick));
        last_tick = ev.tick;
        if (ev.kind == 0u) {
            conductor.push_back(0xFFu);
            conductor.push_back(0x58u);
            conductor.push_back(0x04u);
            conductor.push_back(static_cast<std::uint8_t>(ev.meter.numerator));
            conductor.push_back(denominator_power(ev.meter.denominator));
            conductor.push_back(24u);
            conductor.push_back(8u);
        } else {
            const auto us = microseconds_from_tempo(ev.milli_bpm);
            conductor.push_back(0xFFu);
            conductor.push_back(0x51u);
            conductor.push_back(0x03u);
            conductor.push_back(static_cast<std::uint8_t>((us >> 16u) & 0xFFu));
            conductor.push_back(static_cast<std::uint8_t>((us >> 8u) & 0xFFu));
            conductor.push_back(static_cast<std::uint8_t>(us & 0xFFu));
        }
    }
    write_end_of_track(conductor);
    append_chunk(file, "MTrk", conductor);

    // Tracks 1..N: one SMF track per KJ track (clips + pattern placements bound to that track).
    struct TrackEvent {
        std::int64_t tick{};
        // At equal ticks a note ends first, then a finished source lets go of its controls, the controls of the next
        // one apply, and its notes begin.
        enum Kind : unsigned { note_off, release, control, note_on } kind{};
        std::uint8_t pitch{};
        std::int64_t end_tick{};
        std::uint8_t velocity{};
        unsigned number{}; // Control number of `release` and `control`.
        int value{};
    };
    // Steps no finer than this carry a glide.
    constexpr std::int64_t control_step = ticks_per_quarter / 96;

    for (const auto& track : project.tracks) {
        std::vector<TrackEvent> events;
        const auto emit_source = [&](Tick origin, const MidiSource& src) {
            events.reserve(events.size() + src.notes.size() * 2u);
            for (const auto& note : src.notes) {
                const auto start = origin.value + note.data.start.value;
                const auto end = start + note.data.duration.value;
                events.push_back({start, TrackEvent::note_on, static_cast<std::uint8_t>(note.data.pitch), end,
                                  static_cast<std::uint8_t>(note.data.velocity)});
                events.push_back({end, TrackEvent::note_off, static_cast<std::uint8_t>(note.data.pitch), end, 0u});
            }
            for (const auto& lane : src.controls) {
                const auto send = [&](std::int64_t at, TrackEvent::Kind kind, int value) {
                    events.push_back({origin.value + at, kind, 0, 0, 0, lane.control, value});
                };
                const auto& points = lane.points;
                auto sent = points.front().value;
                send(0, TrackEvent::control, sent);
                for (std::size_t i = 0; i < points.size(); ++i) {
                    if (points[i].value != sent) send(points[i].at.value, TrackEvent::control, sent = points[i].value);
                    if (i + 1 == points.size() || points[i + 1].value == points[i].value) continue;
                    const auto span = points[i + 1].at.value - points[i].at.value;
                    for (auto at = control_step; at < span; at += control_step) {
                        const auto progress = automation_progress(points[i].curve, static_cast<double>(at) / static_cast<double>(span));
                        const auto value = static_cast<int>(std::lround(std::lerp(points[i].value, points[i + 1].value, progress)));
                        if (value != sent) send(points[i].at.value + at, TrackEvent::control, sent = value);
                    }
                }
                if (const auto rest = resting_value(lane.control); rest && sent != *rest)
                    send(src.length.value, TrackEvent::release, *rest);
            }
        };

        for (const auto& clip : track.clips) emit_source(clip.start, source_of(project, clip));
        for (const auto& placement : project.pattern_placements) {
            const auto* pattern = find_pattern(project, placement.pattern);
            if (!pattern) continue;
            for (const auto& lane : pattern->lanes) {
                if (lane.track != track.id) continue;
                if (const auto* src = find_source(project, lane.source)) emit_source(placement.start, *src);
            }
        }

        std::ranges::stable_sort(events, [](const TrackEvent& a, const TrackEvent& b) {
            return std::tie(a.tick, a.kind, a.pitch, a.end_tick, a.velocity, a.number) <
                   std::tie(b.tick, b.kind, b.pitch, b.end_tick, b.velocity, b.number);
        });

        std::vector<std::uint8_t> track_bytes;
        write_track_name_meta(track_bytes, track.name);
        std::int64_t prev_tick = 0;
        for (const auto& ev : events) {
            write_vlq(track_bytes, static_cast<std::uint64_t>(ev.tick - prev_tick));
            prev_tick = ev.tick;
            if (ev.kind == TrackEvent::note_on || ev.kind == TrackEvent::note_off) {
                track_bytes.push_back(ev.kind == TrackEvent::note_on ? 0x90u : 0x80u);
                track_bytes.push_back(ev.pitch);
                track_bytes.push_back(ev.velocity);
            } else if (ev.number == control_pitch_bend) {
                const auto wheel = static_cast<unsigned>(ev.value + pitch_bend_limit);
                track_bytes.push_back(0xE0u);
                track_bytes.push_back(static_cast<std::uint8_t>(wheel & 0x7Fu));
                track_bytes.push_back(static_cast<std::uint8_t>((wheel >> 7u) & 0x7Fu));
            } else if (ev.number == control_pressure) {
                track_bytes.push_back(0xD0u);
                track_bytes.push_back(static_cast<std::uint8_t>(ev.value));
            } else {
                track_bytes.push_back(0xB0u);
                track_bytes.push_back(static_cast<std::uint8_t>(ev.number));
                track_bytes.push_back(static_cast<std::uint8_t>(ev.value));
            }
        }
        write_end_of_track(track_bytes);
        append_chunk(file, "MTrk", track_bytes);
    }

    return file;
}

void write_midi_import_report(std::ostream& out, const MidiImportReport& report) {
    out << "{\"format\":" << report.format
        << ",\"ppq\":" << report.ppq
        << ",\"importedTracks\":" << report.imported_tracks
        << ",\"importedNotes\":" << report.imported_notes
        << ",\"importedControls\":" << report.imported_controls
        << ",\"importedTempos\":" << report.imported_tempos
        << ",\"importedMeters\":" << report.imported_meters
        << ",\"commits\":" << report.commits
        << ",\"zeroLengthNotesClamped\":" << report.zero_length_notes_clamped
        << ",\"unterminatedNotesClosed\":" << report.unterminated_notes_closed
        << ",\"dropped\":{\"controllers\":" << report.dropped.controllers
        << ",\"pitchBend\":" << report.dropped.pitch_bend
        << ",\"programChanges\":" << report.dropped.program_changes
        << ",\"aftertouch\":" << report.dropped.aftertouch
        << ",\"sysex\":" << report.dropped.sysex
        << ",\"otherMeta\":" << report.dropped.other_meta
        << "}}";
}

} // namespace kj
