#include <kj/notes_key.hpp>

#include "json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <locale>
#include <set>
#include <sstream>
#include <utility>

namespace kj {
namespace {

constexpr std::array<const char*, 12> pitch_class_names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

NotesTickRange resolve_range(const Project& project, std::optional<NotesTickRange> explicit_range, std::string_view section,
                        std::string& resolved_section) {
    if (explicit_range && !section.empty())
        throw Error(ErrorCode::invalid, "Choose either a section or an explicit tick range, not both");
    if (!section.empty()) {
        const auto found = std::ranges::find_if(project.markers, [&](const Marker& m) {
            return m.length.value > 0 && m.name == section;
        });
        if (found == project.markers.end())
            throw Error(ErrorCode::missing, "Section does not exist: " + std::string(section));
        resolved_section = found->name;
        return {found->start, Tick{found->start.value + found->length.value}};
    }
    if (explicit_range) {
        if (explicit_range->start.value < 0 || explicit_range->end <= explicit_range->start)
            throw Error(ErrorCode::invalid, "Tick range must have 0 <= start < end");
        return *explicit_range;
    }
    // Whole arrangement: span from 0 to the end of the last clip or pattern placement.
    std::int64_t end = 0;
    for (const auto& track : project.tracks)
        for (const auto& clip : track.clips) end = std::max(end, clip.start.value + clip.length.value);
    for (const auto& placement : project.pattern_placements) {
        const auto* pattern = find_pattern(project, placement.pattern);
        if (pattern) end = std::max(end, placement.start.value + pattern->length.value);
    }
    return {Tick{0}, Tick{end}};
}

PitchMapping resolve_track_mapping(const Project& project, const DeviceCatalog& devices, const Track& track,
                                   const std::function<void(bool reads_audio)>& admit, TrackPitchMapCache* cache) {
    std::vector<std::pair<AudioAssetId, std::shared_ptr<const AudioAssetContent>>> bound_audio;
    if (cache) {
        for (const auto& binding : track.instrument.audio_bindings) {
            const auto* asset = find_asset(project, binding.asset);
            bound_audio.emplace_back(binding.asset, asset ? asset->content : nullptr);
        }
        if (const auto it = cache->entries.find(track.id);
            it != cache->entries.end() && it->second.instrument == track.instrument && it->second.audio == bound_audio) {
            if (!audio_only(track.instrument)) {
                if (const auto* provider = devices.resolve(track.instrument); provider && provider->pitch_mapping && admit)
                    admit(!provider->audio_bindings.empty());
            }
            return it->second.mapping;
        }
    }
    PitchMapping mapping{};
    if (audio_only(track.instrument)) {
        mapping.reason = "Audio-only track has no instrument";
    } else {
        const auto* provider = devices.resolve(track.instrument);
        if (!provider) throw Error(ErrorCode::missing, "The device provider is unavailable");
        const auto effective = devices.effective(track.instrument);
        if (provider->pitch_mapping) {
            const bool reads_audio = !provider->audio_bindings.empty();
            if (admit) admit(reads_audio);
            const auto audio = reads_audio ? available_device_audio(project, *provider, effective) : std::vector<ResolvedAudioAsset>{};
            mapping = provider->pitch_mapping(effective, audio);
        } else if (provider->written_pitch && provider->written_pitch(effective)) {
            mapping = {true, true, 0.0, false, {}};
        } else {
            mapping.reason = "This instrument does not declare a fixed pitch mapping for its current settings";
        }
    }
    if (cache) cache->entries[track.id] = {track.instrument, std::move(bound_audio), mapping};
    return mapping;
}

double rounded(double value, double factor) {
    const double r = std::round(value * factor) / factor;
    return r == 0.0 ? 0.0 : r;
}

void write_pitch_mask(std::ostream& out, unsigned mask) {
    out << '[';
    const char* comma = "";
    for (std::size_t i = 0; i < 12; ++i)
        if ((mask >> i) & 1u) out << std::exchange(comma, ",") << '"' << pitch_class_names[i] << '"';
    out << ']';
}

} // namespace

ProjectNotesKeyResult analyze_project_notes_key(const Project& project, const DeviceCatalog& devices,
                                                std::optional<NotesTickRange> range, std::string_view section,
                                                std::span<const TrackId> selected_tracks,
                                                const std::function<void(bool reads_audio)>& admit,
                                                TrackPitchMapCache* cache) {
    ProjectNotesKeyResult result;
    result.range = resolve_range(project, range, section, result.section_name);

    std::set<TrackId> chosen;
    for (const auto id : selected_tracks) {
        if (std::ranges::find(project.tracks, id, &Track::id) == project.tracks.end())
            throw Error(ErrorCode::missing, "Track does not exist: " + std::to_string(id.value));
        chosen.insert(id);
    }
    const bool explicit_tracks = !chosen.empty();

    struct ActiveTrack {
        const Track* track;
        PitchMapping mapping;
        std::size_t note_count{};
    };
    std::map<TrackId, ActiveTrack> active;

    for (const auto& track : project.tracks) {
        if (explicit_tracks && !chosen.contains(track.id)) continue;
        // Solo is a listening state and is ignored; muted tracks are excluded with a reason.
        if (track.mix.mute) {
            result.tracks_excluded.push_back({track.id, track.name, "Track is muted"});
            continue;
        }
        const auto mapping = resolve_track_mapping(project, devices, track, admit, cache);
        if (!mapping.fixed) {
            result.tracks_excluded.push_back({track.id, track.name,
                                              mapping.reason.empty() ? "No fixed pitch mapping" : mapping.reason});
            continue;
        }
        if (!mapping.follows_keyboard) {
            result.tracks_excluded.push_back({track.id, track.name, "Instrument does not follow keyboard pitch"});
            continue;
        }
        if (mapping.uncertain && !explicit_tracks) {
            result.tracks_excluded.push_back({track.id, track.name, "Instrument pitch mapping rests on an uncertain root"});
            continue;
        }
        active.emplace(track.id, ActiveTrack{&track, mapping, 0});
    }

    if (result.range.end <= result.range.start || active.empty()) {
        for (const auto& track : project.tracks) {
            if (active.contains(track.id))
                result.tracks_excluded.push_back({track.id, track.name, "No notes in range"});
        }
        return result;
    }

    const TempoIndex tempo(project.tempos, 48'000);
    const auto sec_at = [&](Tick tick) { return static_cast<double>(tempo.frame(tick).value) / 48'000.0; };
    const double origin_sec = sec_at(result.range.start);
    const double end_sec = sec_at(result.range.end) - origin_sec;

    std::vector<TimedNote> timed_notes;
    const auto collect = [&](ActiveTrack& target, const MidiSource& source, Tick container_start, Tick container_length) {
        for (const auto& entry : source.notes) {
            if (entry.data.start.value >= container_length.value) continue;
            const auto dur = std::min(entry.data.duration.value, container_length.value - entry.data.start.value);
            const auto note_start = container_start.value + entry.data.start.value;
            const auto note_end = note_start + dur;
            const auto clipped_start = std::max(note_start, result.range.start.value);
            const auto clipped_end = std::min(note_end, result.range.end.value);
            if (clipped_start >= clipped_end) continue;
            const double exact = static_cast<double>(entry.data.pitch) + target.mapping.semitones;
            const int heard = static_cast<int>(std::lround(exact));
            const double s = std::max(0.0, sec_at(Tick{clipped_start}) - origin_sec);
            const double e = sec_at(Tick{clipped_end}) - origin_sec;
            if (e <= s) continue;
            timed_notes.push_back({s, e, heard});
            ++target.note_count;
        }
    };

    for (const auto& track : project.tracks) {
        const auto it = active.find(track.id);
        if (it == active.end()) continue;
        for (const auto& clip : track.clips) {
            const auto* source = find_source(project, clip.source);
            if (source) collect(it->second, *source, clip.start, clip.length);
        }
    }
    for (const auto& placement : project.pattern_placements) {
        const auto* pattern = find_pattern(project, placement.pattern);
        if (!pattern) continue;
        for (const auto& lane : pattern->lanes) {
            const auto it = active.find(lane.track);
            if (it == active.end()) continue;
            const auto* source = find_source(project, lane.source);
            if (source) collect(it->second, *source, placement.start, pattern->length);
        }
    }

    for (const auto& track : project.tracks) {
        const auto it = active.find(track.id);
        if (it == active.end()) continue;
        if (it->second.note_count == 0) {
            result.tracks_excluded.push_back({track.id, track.name, "No notes in range"});
        } else {
            result.tracks_counted.push_back({track.id, track.name, it->second.note_count, it->second.mapping.uncertain});
        }
    }

    result.total_notes = timed_notes.size();
    if (!timed_notes.empty()) result.analysis = analyze_notes_key(timed_notes, end_sec);
    return result;
}

void write_notes_key_json(std::ostream& out, const Project& project, const ProjectNotesKeyResult& result) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    const TempoIndex tempo(project.tempos, 48'000);
    const std::uint64_t start_frame = tempo.frame(result.range.start).value;
    const auto tick_for_sec = [&](double sec) -> std::int64_t {
        const auto frame = start_frame + static_cast<std::uint64_t>(std::max<long long>(0, std::llround(sec * 48'000.0)));
        return std::clamp(tempo.tick(SampleFrame{frame}).value, result.range.start.value, result.range.end.value);
    };

    text << "{\"range\":{\"startTicks\":" << result.range.start.value
         << ",\"endTicks\":" << result.range.end.value;
    if (!result.section_name.empty()) text << ",\"section\":" << json_quote(result.section_name);
    text << "},\"totalNotes\":" << result.total_notes
         << ",\"ambiguous\":" << (result.analysis.candidates.empty() ? "false" : (result.analysis.ambiguous ? "true" : "false"))
         << ",\"candidates\":[";
    for (std::size_t i = 0; i < result.analysis.candidates.size(); ++i) {
        const auto& c = result.analysis.candidates[i];
        text << (i > 0 ? "," : "")
             << "{\"key\":" << json_quote(sample_key_name(c.tonic, c.scale))
             << ",\"tonic\":" << c.tonic
             << ",\"scale\":" << (c.scale == SampleScale::major ? "\"major\"" : "\"minor\"")
             << ",\"score\":" << rounded(c.score, 100.0) << '}';
    }
    text << "],\"changes\":[";
    for (std::size_t i = 0; i < result.analysis.sections.size(); ++i) {
        const auto& s = result.analysis.sections[i];
        const std::int64_t s_start = i == 0 ? result.range.start.value : tick_for_sec(s.start);
        const std::int64_t s_end = i + 1 == result.analysis.sections.size() ? result.range.end.value : tick_for_sec(s.end);
        text << (i > 0 ? "," : "")
             << "{\"startTicks\":" << s_start
             << ",\"endTicks\":" << s_end
             << ",\"key\":" << json_quote(sample_key_name(s.key.tonic, s.key.scale))
             << ",\"tonic\":" << s.key.tonic
             << ",\"scale\":" << (s.key.scale == SampleScale::major ? "\"major\"" : "\"minor\"")
             << ",\"score\":" << rounded(s.key.score, 100.0)
             << ",\"ambiguous\":" << (s.ambiguous ? "true" : "false") << '}';
    }
    text << "],\"scales\":[";
    for (std::size_t i = 0; i < result.analysis.scales.size(); ++i) {
        const auto& sc = result.analysis.scales[i];
        text << (i > 0 ? "," : "") << "{\"names\":[";
        const auto names = sample_scale_names(sc.root, sc.harmonic_minor);
        for (std::size_t j = 0; j < names.size(); ++j)
            text << (j > 0 ? "," : "") << json_quote(names[j]);
        text << "],\"insidePercent\":" << rounded(sc.inside, 10.0) << ",\"notes\":";
        write_pitch_mask(text, sample_scale_notes(sc.root, sc.harmonic_minor));
        text << ",\"outside\":";
        write_pitch_mask(text, sc.outside);
        text << ",\"unused\":";
        write_pitch_mask(text, sc.unused);
        text << '}';
    }
    text << "],\"tracksCounted\":[";
    for (std::size_t i = 0; i < result.tracks_counted.size(); ++i) {
        const auto& t = result.tracks_counted[i];
        text << (i > 0 ? "," : "")
             << "{\"id\":\"" << t.id.value << "\",\"name\":" << json_quote(t.name)
             << ",\"notes\":" << t.notes
             << ",\"uncertain\":" << (t.uncertain ? "true" : "false") << '}';
    }
    text << "],\"tracksExcluded\":[";
    for (std::size_t i = 0; i < result.tracks_excluded.size(); ++i) {
        const auto& t = result.tracks_excluded[i];
        text << (i > 0 ? "," : "")
             << "{\"id\":\"" << t.id.value << "\",\"name\":" << json_quote(t.name)
             << ",\"reason\":" << json_quote(t.reason) << '}';
    }
    text << "]}";
    out << text.str();
}

void write_notes_key(std::ostream& out, const Project& project, const DeviceCatalog& devices,
                     std::optional<NotesTickRange> range, std::string_view section,
                     std::span<const TrackId> selected_tracks,
                     const std::function<void(bool reads_audio)>& admit,
                     TrackPitchMapCache* cache) {
    const auto result = analyze_project_notes_key(project, devices, range, section, selected_tracks, admit, cache);
    write_notes_key_json(out, project, result);
}

} // namespace kj
