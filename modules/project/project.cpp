#include <kj/project.hpp>

#include <algorithm>
#include <unordered_set>

namespace kj {
namespace {

void require(bool valid, const char* message) {
    if (!valid) throw Error(ErrorCode::invalid, message);
}

bool valid_range(Tick start, Tick length, std::int64_t end) {
    return start.value >= 0 && start.value < end && length.value > 0 &&
           length.value <= end - start.value;
}

auto locate_source(auto& project, SourceId id) {
    const auto found = std::ranges::lower_bound(project.sources, id, {}, &MidiSource::id);
    return found == project.sources.end() || found->id != id ? nullptr : &*found;
}

} // namespace

int SynthConfig::get(SynthParameter parameter) const {
    switch (parameter) {
    case SynthParameter::waveform: return static_cast<int>(waveform);
    case SynthParameter::level: return level;
    case SynthParameter::attack: return attack;
    case SynthParameter::decay: return decay;
    case SynthParameter::sustain: return sustain;
    case SynthParameter::release: return release;
    }
    throw Error(ErrorCode::invalid, "Unknown synthesizer parameter");
}

void SynthConfig::set(SynthParameter parameter, int value) {
    const auto index = static_cast<unsigned>(parameter);
    require(index < std::size(synth_parameters), "Unknown synthesizer parameter");
    const auto& info = synth_parameters[index];
    require(value >= info.minimum && value <= info.maximum, "Synthesizer parameter outside its range");
    switch (parameter) {
    case SynthParameter::waveform: waveform = static_cast<Waveform>(value); break;
    case SynthParameter::level: level = value; break;
    case SynthParameter::attack: attack = value; break;
    case SynthParameter::decay: decay = value; break;
    case SynthParameter::sustain: sustain = value; break;
    case SynthParameter::release: release = value; break;
    }
}

Project::Project(std::string project_name, unsigned initial_tempo, std::uint64_t next_entity,
                 std::vector<Track> project_tracks, std::vector<MidiSource> project_sources,
                 std::uint64_t next_source)
    : name(std::move(project_name)), next_id(next_entity), tracks(std::move(project_tracks)),
      sources(std::move(project_sources)), next_source_id(next_source) {
    tempos.front().milli_bpm = initial_tempo;
}

const MidiSource* find_source(const Project& project, SourceId id) { return locate_source(project, id); }
MidiSource* find_source(Project& project, SourceId id) { return locate_source(project, id); }

const MidiSource& source_of(const Project& project, const MidiClip& clip) {
    if (const auto* source = find_source(project, clip.source)) return *source;
    throw Error(ErrorCode::missing, "MIDI placement references a missing source");
}

std::size_t source_uses(const Project& project, SourceId id) {
    std::size_t uses = 0;
    for (const auto& track : project.tracks)
        uses += static_cast<std::size_t>(std::ranges::count(track.clips, id, &MidiClip::source));
    return uses;
}

void validate(const Project& project) {
    require(valid_name(project.name), "Invalid project name");
    require(project.master_gain >= silent_gain && project.master_gain <= max_gain, "Invalid master gain");
    validate_tempo_map(project.tempos);
    validate_meter_map(project.meters);
    require(project.next_timing_id >= 3 && project.next_timing_id <= max_entity_id + 1,
            "Invalid next timing point ID");
    std::unordered_set<std::uint64_t> timing_ids;
    const auto check_timing = [&](const auto& points) {
        for (const auto& point : points)
            require(point.id.value < project.next_timing_id && timing_ids.insert(point.id.value).second,
                    "Duplicate timing point ID or ID outside allocator range");
    };
    check_timing(project.tempos);
    check_timing(project.meters);
    require(project.next_id > 0 && project.next_id <= max_entity_id + 1, "Invalid next entity ID");
    require(project.next_source_id > 0 && project.next_source_id <= max_entity_id + 1,
            "Invalid next source ID");
    if (project.sources.size() > max_entities) throw Error(ErrorCode::limit, "Project entity limit exceeded");
    std::unordered_set<std::uint64_t> ids;
    const auto check_id = [&](auto id) {
        if (ids.size() == max_entities) throw Error(ErrorCode::limit, "Project entity limit exceeded");
        require(id.value > 0 && id.value < project.next_id, "Entity ID outside allocator range");
        require(ids.insert(id.value).second, "Duplicate entity ID");
    };
    SourceId prior{};
    for (const auto& source : project.sources) {
        require(source.id > prior && source.id.value < project.next_source_id,
                "Source IDs must be unique, ordered and below the source allocator");
        prior = source.id;
        require(valid_name(source.name), "Invalid MIDI source name");
        require(valid_range({}, source.length, max_tick), "Invalid MIDI source length");
        for (const auto& note : source.notes) {
            check_id(note.id);
            require(valid_range(note.data.start, note.data.duration, source.length.value),
                    "Note must fit in its MIDI source");
            require(note.data.pitch <= 127 && note.data.velocity > 0 &&
                    note.data.velocity <= 127, "Invalid MIDI pitch or velocity");
        }
    }
    for (const auto& track : project.tracks) {
        check_id(track.id);
        require(valid_name(track.name), "Invalid track name");
        require(track.mix.gain >= silent_gain && track.mix.gain <= max_gain &&
                track.mix.pan >= -pan_limit && track.mix.pan <= pan_limit, "Invalid track gain or pan");
        const auto& instrument = track.instrument;
        require(instrument.type == InstrumentType::reference_sine ||
                instrument.type == InstrumentType::poly_synth, "Unknown instrument type");
        require(instrument.type != InstrumentType::reference_sine || instrument.synth == SynthConfig{},
                "Reference sine has no editable parameters");
        for (const auto& info : synth_parameters) {
            const auto value = instrument.synth.get(info.id);
            require(value >= info.minimum && value <= info.maximum, "Invalid instrument parameter");
        }
        for (const auto& clip : track.clips) {
            check_id(clip.id);
            require(valid_name(clip.name), "Invalid clip name");
            require(valid_range(clip.start, clip.length, max_tick), "Invalid clip range");
            const auto* source = find_source(project, clip.source);
            require(source != nullptr, "MIDI placement references a missing source");
            require(clip.length == source->length, "MIDI placement must cover its complete source");
        }
    }
}

} // namespace kj
