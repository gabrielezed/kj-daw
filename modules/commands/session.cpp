#include <kj/item_instrument.hpp>
#include <kj/session.hpp>
#include <kj/sound_settings.hpp>
#include "curve_cut.hpp"
#include "part_versions.hpp"
#include "sound_versions.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

namespace kj {

Command::Command(const Command&) = default;
Command::Command(Command&&) noexcept = default;
Command& Command::operator=(const Command&) = default;
Command& Command::operator=(Command&&) noexcept = default;
Command::~Command() = default;
namespace {

template<class Entity, class Key>
auto find(std::vector<Entity>& entities, Key id) {
    return std::ranges::find(entities, id, &Entity::id);
}

template<class Entity, class Key>
Entity& get(std::vector<Entity>& entities, Key id) {
    const auto result = find(entities, id);
    if (result == entities.end()) throw Error(ErrorCode::missing, "Entity does not exist");
    return *result;
}

auto& notes(Project& project, NoteId id) {
    for (auto& source : project.sources)
        if (find(source.notes, id) != source.notes.end()) return source.notes;
    refuse_missing(project, id.value, "Note does not exist");
}

template<class Entity, class Key>
void erase(std::vector<Entity>& entities, Key id) {
    const auto result = find(entities, id);
    if (result == entities.end()) throw Error(ErrorCode::missing, "Entity does not exist");
    entities.erase(result);
}

std::vector<std::size_t> note_indices(const MidiSource& clip, const std::vector<NoteId>& ids) {
    if (clip.length.value <= 0 || clip.length.value > max_tick)
        throw Error(ErrorCode::invalid, "Invalid clip length");
    if (ids.empty() || ids.size() > max_batch)
        throw Error(ErrorCode::limit, "Select between 1 and 1024 notes");
    std::set<NoteId> expected(ids.begin(), ids.end());
    if (expected.size() != ids.size()) throw Error(ErrorCode::invalid, "Duplicate note ID");
    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < clip.notes.size(); ++i)
        if (expected.erase(clip.notes[i].id) != 0) selected.push_back(i);
    if (!expected.empty()) throw Error(ErrorCode::missing, "Note does not belong to the requested clip");
    return selected;
}

// Which command of a batch causes a problem that shows only once the whole batch has been applied.
struct Trace {
    struct Device {
        std::uint64_t channel{}; // The track of an instrument.
        SlotId slot{};           // Zero for an instrument.
        std::optional<std::size_t> command; // Empty when several commands changed the device.
    };
    struct RemovedGroup { GroupId id; std::string name; std::size_t command{}; };
    struct MeterChange { std::size_t command{}; const char* field{}; };
    std::size_t command{}; // The one being applied.
    // DEVICE-002: devices whose cross-field rules wait for the end of the batch.
    std::vector<Device> devices{};
    std::vector<RemovedGroup> groups{};
    std::map<std::uint64_t, MeterChange> meters{}; // Points off a bar line, by ID, with the change that left them there.
};

struct Apply {
    Project& project;
    const DeviceCatalog& devices;
    const MediaServices& media;
    std::vector<std::uint64_t>& created;
    std::vector<SourceId>& created_sources;
    std::vector<std::uint64_t>& created_timing;
    std::vector<AudioAssetId>& created_assets;
    std::size_t creation_limit;
    Trace trace{};
    std::size_t measurements{}, library_sounds{};
    std::vector<std::string> missing_sounds{};
    std::vector<AlignTrackPhaseReport> alignments{};
    static constexpr auto deferred = DeviceCatalog::Check::deferred;

    void defer(TrackId track) { defer(track.value, {}); }
    void defer(std::uint64_t channel, SlotId slot) {
        for (auto& device : trace.devices)
            if (device.channel == channel && device.slot == slot) {
                if (device.command != trace.command) device.command.reset();
                return;
            }
        trace.devices.push_back({channel, slot, trace.command});
    }
    // Remembers which command moved a meter point off a bar line. A later command of the batch can still repair it.
    void trace_meters(const char* field) {
        auto points = project.meters;
        std::ranges::sort(points, {}, &MeterPoint::start);
        std::map<std::uint64_t, Trace::MeterChange> off;
        for (const auto& entry : meters_off_bar(points)) {
            const auto known = trace.meters.find(entry.point.id.value);
            off.emplace(entry.point.id.value, known == trace.meters.end() ? Trace::MeterChange{trace.command, field} : known->second);
        }
        trace.meters = std::move(off);
    }
    // Applies each touched device's provider rules once, to its final state in the batch.
    // Applies the rules between parameters that wait for the end of a batch. A reader in the middle of one keeps a device
    // that breaks them as it is.
    void finish(bool reading = false) {
        const auto complete = [&](const Trace::Device& device, auto& state, DeviceTags& tags, auto&& effective) {
            try {
                auto settled = effective(state);
                if (!tags.empty()) carry_tags(tags, settings_mark(state), settings_mark(settled));
                state = std::move(settled);
            } catch (const Error& error) {
                if (reading) return;
                if (!device.command) throw;
                throw Error(error.code, error.what(), {*device.command, {}, {}, {}, {}});
            }
        };
        for (const auto& device : trace.devices) {
            if (device.slot.value) continue;
            if (const auto found = std::ranges::find(project.tracks, TrackId{device.channel}, &Track::id); found != project.tracks.end() && !audio_only(found->instrument))
                complete(device, found->instrument, found->instrument_tags, [&](const DeviceState& state) { return devices.effective(state); });
        }
        for (const auto& device : trace.devices) {
            const auto channel = device.channel;
            const auto slot = device.slot;
            if (!slot.value) continue;
            auto* inserts = channel == 0 ? &project.master_inserts : nullptr;
            for (auto& group : project.groups) if (group.id.value == channel) inserts = &group.inserts;
            if (!inserts)
                if (const auto found = std::ranges::find(project.tracks, TrackId{channel}, &Track::id); found != project.tracks.end())
                    inserts = &found->inserts;
            if (!inserts) continue;
            const auto insert = std::ranges::find(*inserts, slot, &Insert::id);
            if (insert != inserts->end() && !insert->state.type.empty())
                complete(device, insert->state, insert->tags, [&](const DeviceState& state) { return devices.effective_effect(state); });
        }
    }

    void require_capacity() const {
        if (created.size() + created_sources.size() + created_timing.size() + created_assets.size() >= creation_limit)
            throw Error(ErrorCode::limit, "Transaction creation limit exceeded");
    }

    std::uint64_t allocate() {
        require_capacity();
        if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Entity ID space exhausted");
        const auto id = project.next_id++;
        created.push_back(id);
        return id;
    }

    // An ID for what a receipt does not list: notes of a copy, and what waits in a version.
    std::uint64_t hidden() {
        if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Entity ID space exhausted");
        return project.next_id++;
    }
    SourceId next_source() {
        if (project.next_source_id > max_entity_id) throw Error(ErrorCode::limit, "Source ID space exhausted");
        return {project.next_source_id++};
    }

    auto& clips(ClipId id) {
        for (auto& track : project.tracks)
            if (find(track.clips, id) != track.clips.end()) return track.clips;
        refuse_missing(project, id.value, "Entity does not exist");
    }
    auto& placement(ClipId id) { return get(clips(id), id); }
    MidiSource& source(SourceId id) {
        if (auto* found = find_source(project, id)) return *found;
        throw Error(ErrorCode::missing, "MIDI source does not exist");
    }
    MidiSource& source(ClipId id) { return source(placement(id).source); }

    SourceId add_source(MidiSource value) {
        require_capacity();
        value.id = next_source();
        const auto id = value.id;
        project.sources.push_back(std::move(value));
        created_sources.push_back(id);
        return id;
    }

    SourceId clone_source(SourceId id, const std::string* name = nullptr) {
        auto value = source(id);
        if (name) value.name = *name;
        for (auto& note : value.notes) note.id = {allocate()};
        return add_source(std::move(value));
    }

    PatternId clone_pattern(PatternId id, const std::string* name = nullptr) {
        auto copy = get(project.patterns, id);
        copy.id = {allocate()};
        if (name) copy.name = *name;
        std::map<SourceId, SourceId> copies;
        for (auto& lane : copy.lanes) {
            lane.id = {allocate()};
            const auto [entry, added] = copies.try_emplace(lane.source);
            if (added) entry->second = clone_source(lane.source);
            lane.source = entry->second;
        }
        project.patterns.push_back(std::move(copy));
        return project.patterns.back().id;
    }

    void operator()(const AddPattern& cmd) {
        project.patterns.push_back({{allocate()}, cmd.name, cmd.length, {}});
    }
    void operator()(const RenamePattern& cmd) { get(project.patterns, cmd.pattern).name = cmd.name; }
    void operator()(const ResizePattern& cmd) {
        auto& pattern = get(project.patterns, cmd.pattern);
        if (pattern.length == cmd.length) return;
        std::set<SourceId> sources;
        for (const auto& lane : pattern.lanes) sources.insert(lane.source);
        for (const auto& track : project.tracks)
            for (const auto& clip : track.clips)
                if (sources.contains(clip.source))
                    throw Error(ErrorCode::invalid, "Pattern resize requires sources unused by ordinary clips");
        for (const auto& part : project.parts)
            for (const auto& version : part.versions)
                for (const auto& clip : version.content.clips)
                    if (sources.contains(clip.source) && !std::ranges::binary_search(version.content.sources, clip.source, {}, &MidiSource::id))
                        throw Error(ErrorCode::invalid, "Pattern resize requires sources unused by the variants that are not playing");
        for (const auto& other : project.patterns)
            if (other.id != pattern.id)
                for (const auto& lane : other.lanes)
                    if (sources.contains(lane.source))
                        throw Error(ErrorCode::invalid, "Pattern resize requires sources unused by other patterns");
        for (const auto id : sources) {
            source(id).length = cmd.length;
            fit_controls(source(id));
        }
        pattern.length = cmd.length;
    }
    void operator()(const DuplicatePattern& cmd) { clone_pattern(cmd.pattern, &cmd.name); }
    void operator()(const RemovePattern& cmd) {
        if (std::ranges::find(project.pattern_placements, cmd.pattern, &PatternPlacement::pattern) !=
            project.pattern_placements.end())
            throw Error(ErrorCode::invalid, "Remove the pattern's arrangement placements first");
        for (const auto& part : project.parts)
            for (const auto& [variant, content] : part.versions)
                if (std::ranges::find(content.placements, cmd.pattern, &PatternPlacement::pattern) != content.placements.end())
                    throw Error(ErrorCode::invalid, "A variant that is not playing uses this pattern. Remove its placements there or the variant first");
        erase(project.patterns, cmd.pattern);
    }
    void operator()(const AddPatternLane& cmd) {
        auto& pattern = get(project.patterns, cmd.pattern);
        get(project.tracks, cmd.track);
        const auto id = cmd.source.value == 0 ? add_source({{}, cmd.name, pattern.length, {}}) : cmd.source;
        source(id);
        pattern.lanes.push_back({{allocate()}, cmd.name, cmd.track, id});
    }
    void operator()(const RenamePatternLane& cmd) {
        get(get(project.patterns, cmd.pattern).lanes, cmd.lane).name = cmd.name;
    }
    void operator()(const BindPatternLane& cmd) {
        get(project.tracks, cmd.track);
        get(get(project.patterns, cmd.pattern).lanes, cmd.lane).track = cmd.track;
    }
    void operator()(const ReorderPatternLane& cmd) {
        auto& lanes = get(project.patterns, cmd.pattern).lanes;
        auto& lane = get(lanes, cmd.lane);
        if (cmd.position >= lanes.size()) throw Error(ErrorCode::invalid, "Pattern lane position is out of range");
        const auto old = lanes.begin() + (&lane - lanes.data());
        const auto target = lanes.begin() + static_cast<std::ptrdiff_t>(cmd.position);
        if (old < target) std::rotate(old, old + 1, target + 1);
        else std::rotate(target, old, old + 1);
    }
    void operator()(const RemovePatternLane& cmd) { erase(get(project.patterns, cmd.pattern).lanes, cmd.lane); }
    PatternPlacement& placed(PatternPlacementId id) {
        const auto found = find(project.pattern_placements, id);
        if (found == project.pattern_placements.end()) refuse_missing(project, id.value, "Entity does not exist");
        return *found;
    }
    void operator()(const PlacePattern& cmd) {
        get(project.patterns, cmd.pattern);
        project.pattern_placements.push_back({{allocate()}, cmd.pattern, cmd.start});
    }
    void operator()(const MovePatternPlacement& cmd) {
        placed(cmd.placement).start = cmd.start;
    }
    void operator()(const DuplicatePatternPlacement& cmd) {
        const auto original = placed(cmd.placement).pattern;
        const PatternPlacementId id{allocate()};
        const auto pattern = cmd.independent ? clone_pattern(original) : original;
        project.pattern_placements.push_back({id, pattern, cmd.start});
    }
    void operator()(const MakePatternUnique& cmd) {
        auto& placement = placed(cmd.placement);
        placement.pattern = clone_pattern(placement.pattern);
    }
    void operator()(const RemovePatternPlacement& cmd) {
        placed(cmd.placement);
        erase(project.pattern_placements, cmd.placement);
    }

    std::uint64_t allocate_timing(std::size_t size) {
        require_capacity();
        if (size >= max_timing_points || project.next_timing_id > max_entity_id)
            throw Error(ErrorCode::limit, "Timing point limit exceeded");
        const auto id = project.next_timing_id++;
        created_timing.push_back(id);
        return id;
    }

    static void require_non_initial(Tick start) {
        if (start.value == 0) throw Error(ErrorCode::invalid, "The initial timing point must remain at tick zero");
    }

    void operator()(const SetTempo& cmd) {
        if (project.tempos.size() != 1)
            throw Error(ErrorCode::invalid, "Variable tempo map: use tempo.edit-point for the intended point");
        project.tempos.front().milli_bpm = cmd.milli_bpm;
    }
    void operator()(const AddTempoPoint& cmd) {
        require_non_initial(cmd.start);
        project.tempos.push_back({{allocate_timing(project.tempos.size())}, cmd.start, cmd.milli_bpm});
    }
    void operator()(const EditTempoPoint& cmd) { get(project.tempos, cmd.point).milli_bpm = cmd.milli_bpm; }
    void operator()(const MoveTempoPoint& cmd) {
        auto& point = get(project.tempos, cmd.point);
        if (point.start == cmd.start) return;
        require_non_initial(point.start);
        require_non_initial(cmd.start);
        point.start = cmd.start;
    }
    void operator()(const RemoveTempoPoint& cmd) {
        require_non_initial(get(project.tempos, cmd.point).start);
        erase(project.tempos, cmd.point);
    }
    void operator()(const SetTempoRamp& cmd) { get(project.tempos, cmd.point).ramp = cmd.ramp; }
    void operator()(const AddMeterPoint& cmd) {
        require_non_initial(cmd.start);
        project.meters.push_back({{allocate_timing(project.meters.size())}, cmd.start, cmd.meter});
        trace_meters("start");
    }
    void operator()(const EditMeterPoint& cmd) {
        get(project.meters, cmd.point).meter = cmd.meter;
        trace_meters("point");
    }
    void operator()(const MoveMeterPoint& cmd) {
        auto& point = get(project.meters, cmd.point);
        if (point.start == cmd.start) return;
        require_non_initial(point.start);
        require_non_initial(cmd.start);
        point.start = cmd.start;
        trace_meters("start");
    }
    void operator()(const RemoveMeterPoint& cmd) {
        require_non_initial(get(project.meters, cmd.point).start);
        erase(project.meters, cmd.point);
        trace_meters("point");
    }
    void operator()(const AddMarker& cmd) {
        project.markers.push_back({{allocate()}, cmd.name, cmd.start, cmd.length});
    }
    void operator()(const RenameMarker& cmd) { get(project.markers, cmd.marker).name = cmd.name; }
    void operator()(const MoveMarker& cmd) { get(project.markers, cmd.marker).start = cmd.start; }
    void operator()(const ResizeMarker& cmd) { get(project.markers, cmd.marker).length = cmd.length; }
    void operator()(const RemoveMarker& cmd) { erase(project.markers, cmd.marker); }
    void operator()(const SetMidiOutput& cmd) { get(project.tracks, cmd.track).midi_output = cmd.route; }
    void operator()(const SetMidiInput& cmd) { get(project.tracks, cmd.track).midi = cmd.route; }
    void operator()(const SetTrackRole& cmd) { get(project.tracks, cmd.track).role = cmd.role; }
    void operator()(const AddRelation& cmd) {
        for (const auto track : {cmd.from, cmd.to}) static_cast<void>(get(project.tracks, track));
        if (cmd.from == cmd.to) throw Error(ErrorCode::invalid, "A track cannot relate to itself");
        // It says what is already known, a rejected relation included, so that an agent does not propose it again.
        if (const auto* known = find_relation(project, cmd.kind, cmd.from, cmd.to))
            throw Error(ErrorCode::invalid, "These tracks already have this relation: " + std::to_string(known->id.value) + ", " +
                        std::string(name_of(known->state)) + ". Change its state or remove it");
        project.relations.push_back({{allocate()}, cmd.kind, cmd.from, cmd.to, cmd.state, cmd.author, cmd.note});
    }
    void operator()(const SetRelationState& cmd) { get(project.relations, cmd.relation).state = cmd.state; }
    void operator()(const SetRelationNote& cmd) { get(project.relations, cmd.relation).note = cmd.note; }
    void operator()(const MeasureRelation& cmd) {
        auto& relation = get(project.relations, cmd.relation);
        if (!measurable(relation.kind)) throw Error(ErrorCode::invalid, "Only same-source and bleed relations can be measured");
        const auto placed = placed_pair(project, relation.from, relation.to);
        if (!placed) throw Error(ErrorCode::invalid, "These tracks have no recordings of the same sample rate that play together, apart from muted, reversed, stretched or transposed items");
        if (!media.measure) throw Error(ErrorCode::invalid, "This client cannot measure recordings");
        if (++measurements > max_measurements)
            throw Error(ErrorCode::limit, "One batch measures up to " + std::to_string(max_measurements) + " relations");
        relation.measured = media.measure(project, *placed);
    }
    void operator()(const RemoveRelation& cmd) { erase(project.relations, cmd.relation); }
    void check_script_name(const std::string& name, ScriptId own = {}) const {
        for (const auto& script : project.scripts)
            if (script.name == name && script.id != own)
                throw Error(ErrorCode::invalid, "The project already has a script with this name: " + std::to_string(script.id.value));
    }
    void operator()(const AddScript& cmd) {
        check_script_name(cmd.name);
        project.scripts.push_back({{allocate()}, cmd.name, cmd.source, cmd.arguments, cmd.seed, std::string(script_runtime)});
    }
    void operator()(const RenameScript& cmd) {
        check_script_name(cmd.name, cmd.script);
        get(project.scripts, cmd.script).name = cmd.name;
    }
    void operator()(const SetScriptSource& cmd) {
        auto& script = get(project.scripts, cmd.script);
        script.source = cmd.source;
        script.runtime = script_runtime;
    }
    void operator()(const AppendScriptSource& cmd) {
        auto& source = get(project.scripts, cmd.script).source;
        // Here too, because a batch could append without end before its result is checked.
        if (source.size() + cmd.source.size() > max_script_bytes) throw Error(ErrorCode::limit, "A script is limited to 64 KiB");
        source += cmd.source;
    }
    void operator()(const SetScriptArguments& cmd) {
        auto& script = get(project.scripts, cmd.script);
        script.arguments = cmd.arguments;
        script.seed = cmd.seed;
    }
    void operator()(const SetScriptResults& cmd) { get(project.scripts, cmd.script).results = cmd.results; }
    void operator()(const RemoveScript& cmd) { erase(project.scripts, cmd.script); }
    void operator()(const AddTrack& cmd) {
        auto instrument = devices.default_type().empty() ? DeviceState{} : devices.defaults(devices.default_type());
        project.tracks.push_back({{allocate()}, cmd.name, {}, std::move(instrument)});
    }
    void operator()(const AddChildTrack& cmd) {
        const auto parent = std::ranges::find(project.tracks, cmd.parent, &Track::id);
        if (parent == project.tracks.end()) throw Error(ErrorCode::missing, "Parent track not found");
        Track child{{allocate()}, cmd.name, {}};
        if (!devices.default_type().empty()) child.instrument = devices.defaults(devices.default_type());
        child.parent = cmd.parent;
        child.output = {cmd.parent.value};
        project.tracks.insert(parent + 1, std::move(child));
    }
    // ADR-091: a track that played through its parent follows the new one, and a root track that went to the master
    // goes through the parent it moves into. Any other output was chosen and stays.
    void nest(Track& track, TrackId parent) {
        if (track.parent == parent) return;
        // The sounds that wait follow by the same rule.
        edit_waiting_sounds(project, [&](std::uint64_t channel, SoundContent& content) {
            if (channel != track.id.value) return false;
            const bool follows = track.parent.value ? content.output.value == track.parent.value : !content.output.value;
            if (follows) content.output = {parent.value};
            return follows;
        });
        if (plays_into_parent(track) || (!track.parent.value && !track.output.value)) track.output = {parent.value};
        track.parent = parent;
    }
    void operator()(const SetTrackParent& cmd) {
        auto& tracks = project.tracks;
        const auto first = find(tracks, cmd.track);
        if (first == tracks.end()) throw Error(ErrorCode::missing, "Track not found");
        if (first->parent == cmd.parent) return;
        const auto parent = cmd.parent.value ? find(tracks, cmd.parent) : tracks.end();
        if (cmd.parent.value && parent == tracks.end()) throw Error(ErrorCode::missing, "Parent track not found");

        // A subtree is contiguous in project order. Keep all descendant IDs and sibling order.
        std::set<TrackId> subtree{cmd.track};
        auto last = first + 1;
        while (last != tracks.end() && subtree.contains(last->parent)) {
            subtree.insert(last->id);
            ++last;
        }
        if (subtree.contains(cmd.parent)) throw Error(ErrorCode::invalid, "Cannot nest a track inside itself or a descendant");
        nest(*first, cmd.parent);
        const auto destination = cmd.parent.value ? parent + 1 : tracks.end();
        if (destination < first) std::rotate(destination, first, last);
        else if (destination > last) std::rotate(first, last, destination);
    }
    void operator()(const SetTrackAudio& cmd) {
        auto& track = get(project.tracks, cmd.track);
        track.regions.clear();
        if (!cmd.asset.value) return;
        const auto* asset = find_asset(project, cmd.asset);
        if (!asset) throw Error(ErrorCode::missing, "Audio asset does not exist");
        track.regions.push_back({{allocate()}, cmd.asset, cmd.start, 0, asset->metadata.frames});
    }
    void operator()(const MoveTrack& cmd) {
        auto& tracks = project.tracks;
        const auto first = find(tracks, cmd.track);
        if (first == tracks.end()) throw Error(ErrorCode::missing, "Track not found");
        if (cmd.parent.value && find(tracks, cmd.parent) == tracks.end()) throw Error(ErrorCode::missing, "Parent track not found");
        // A subtree is contiguous in project order. Detach it, then insert it among the new siblings.
        std::set<TrackId> subtree{cmd.track};
        auto last = first + 1;
        while (last != tracks.end() && subtree.contains(last->parent)) {
            subtree.insert(last->id);
            ++last;
        }
        if (subtree.contains(cmd.parent)) throw Error(ErrorCode::invalid, "Cannot nest a track inside itself or a descendant");
        std::vector<Track> moved(std::make_move_iterator(first), std::make_move_iterator(last));
        tracks.erase(first, last);
        nest(moved.front(), cmd.parent);
        std::size_t siblings = 0;
        auto destination = tracks.end();
        std::set<TrackId> inside{cmd.parent};
        auto it = cmd.parent.value ? find(tracks, cmd.parent) + 1 : tracks.begin();
        for (; it != tracks.end(); ++it) {
            if (cmd.parent.value && !inside.contains(it->parent)) break;
            inside.insert(it->id);
            if (it->parent != cmd.parent) continue;
            if (siblings++ == cmd.position) { destination = it; break; }
        }
        if (destination == tracks.end()) {
            if (cmd.position > siblings) throw Error(ErrorCode::invalid, "Track position is out of range");
            destination = it;
        }
        tracks.insert(destination, std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()));
    }
    void operator()(const SplitClip& cmd) {
        auto& owner = clips(cmd.clip);
        auto& clip = get(owner, cmd.clip);
        const auto cut = cmd.at.value - clip.start.value;
        const auto first = static_cast<std::ptrdiff_t>(created.size());
        if (cut <= 0 || cut >= clip.length.value) throw Error(ErrorCode::invalid, "Split position must be inside the clip");
        const auto original = clip.source;
        auto left = source(original);
        MidiSource right{{}, left.name, {clip.length.value - cut}, {}};
        std::vector<Note> kept;
        for (const auto& note : left.notes) {
            if (note.data.start.value < cut) {
                auto truncated = note;
                truncated.data.duration.value = std::min(note.data.duration.value, cut - note.data.start.value);
                kept.push_back(truncated);
            } else {
                auto shifted = note.data;
                shifted.start.value -= cut;
                right.notes.push_back({{allocate()}, shifted});
            }
        }
        left.notes = std::move(kept);
        for (const auto& lane : left.controls) {
            auto& points = right.controls.emplace_back(ControlLane{lane.control, {cut_points(lane.points, {cut}).point}}).points;
            points.front().at = {};
            for (const auto& point : lane.points)
                if (point.at.value > cut) points.push_back({{point.at.value - cut}, point.value, point.curve});
        }
        left.length = {cut};
        fit_controls(left);
        // Other placements of a linked source keep the original material unchanged.
        const auto shared = source_uses(project, original) > 1;
        SourceId left_id = original;
        if (shared) {
            for (auto& note : left.notes) note.id = {allocate()};
            left_id = add_source(std::move(left));
        } else {
            source(original) = std::move(left);
        }
        const auto right_id = add_source(std::move(right));
        auto& target = get(clips(cmd.clip), cmd.clip);
        target.source = left_id;
        target.length = {cut};
        auto tail = target;
        tail.id = {allocate()};
        // The first ID a command creates is its main result, before the notes that moved with it.
        std::rotate(created.begin() + first, created.end() - 1, created.end());
        tail.start.value += cut;
        tail.length = {source(right_id).length};
        tail.source = right_id;
        clips(cmd.clip).push_back(std::move(tail));
    }
    AudioRegion& region(AudioRegionId id, Track** owner = nullptr) {
        for (auto& track : project.tracks)
            for (auto& item : track.regions)
                if (item.id == id) {
                    if (owner) *owner = &track;
                    return item;
                }
        refuse_missing(project, id.value, "Audio region does not exist");
    }
    const AudioAsset& region_asset(AudioAssetId id) const {
        const auto* asset = find_asset(project, id);
        if (!asset) throw Error(ErrorCode::missing, "Audio asset does not exist");
        return *asset;
    }
    void operator()(const AddAudioRegion& cmd) {
        auto& track = get(project.tracks, cmd.track);
        region_asset(cmd.asset);
        track.regions.push_back({{allocate()}, cmd.asset, cmd.start, cmd.offset, cmd.frames});
    }
    void operator()(const MoveAudioRegion& cmd) {
        Track* owner{};
        auto moved = region(cmd.region, &owner);
        moved.start = cmd.start;
        auto& target = get(project.tracks, cmd.track);
        if (&target == owner) {
            region(cmd.region) = moved;
            return;
        }
        erase(owner->regions, cmd.region);
        target.regions.push_back(moved);
    }
    void operator()(const TrimAudioRegion& cmd) {
        auto& item = region(cmd.region);
        // Fades stay attached to their timeline ends and shrink to fit a shorter region.
        auto removed_head = cmd.offset > item.offset ? cmd.offset - item.offset : 0;
        if (cmd.frames > max_audio_asset_samples) throw Error(ErrorCode::invalid, "Audio region exceeds its asset");
        const auto old_end = item.offset + item.frames, new_end = cmd.offset + cmd.frames;
        auto removed_tail = old_end > new_end ? old_end - new_end : 0;
        // The snap point stays on its sound, and goes with it when the trim cuts it off.
        if (item.snap) {
            const auto sound = item.reversed ? old_end - item.snap : item.offset + item.snap;
            const auto first = item.reversed ? new_end : cmd.offset;
            const auto snap = item.reversed ? first - std::min(first, sound) : sound - std::min(first, sound);
            item.snap = snap < cmd.frames ? snap : 0;
        }
        if (item.reversed) std::swap(removed_head, removed_tail);
        if (removed_head) removed_head = played_frames(removed_head, item.stretch);
        if (removed_tail) removed_tail = played_frames(removed_tail, item.stretch);
        item.start = cmd.start;
        // Alternate takes follow the window shift of the active take.
        for (auto& take : item.takes) {
            if (cmd.offset < item.offset && take.offset < item.offset - cmd.offset)
                throw Error(ErrorCode::invalid, "Trim exceeds an alternate take");
            take.offset = take.offset + cmd.offset - item.offset;
        }
        item.offset = cmd.offset;
        item.frames = cmd.frames;
        item.fade_in = std::min(item.fade_in > removed_head ? item.fade_in - removed_head : 0, played_frames(item));
        item.fade_out = std::min(item.fade_out > removed_tail ? item.fade_out - removed_tail : 0, played_frames(item) - item.fade_in);
    }
    void operator()(const SetRegionFades& cmd) {
        auto& item = region(cmd.region);
        const auto played = played_frames(item);
        if (cmd.fade_in > played || cmd.fade_out > played - cmd.fade_in)
            throw Error(ErrorCode::invalid, "Fades must fit inside the region without overlapping");
        item.fade_in = cmd.fade_in;
        item.fade_out = cmd.fade_out;
    }
    void operator()(const SetRegionProperties& cmd) {
        auto& item = region(cmd.region);
        if (cmd.gain < silent_gain || cmd.gain > max_gain || cmd.colour > 0xffffff)
            throw Error(ErrorCode::invalid, "Invalid audio region gain or colour");
        item.gain = cmd.gain;
        item.muted = cmd.muted;
        if (item.snap && item.reversed != cmd.reversed) item.snap = item.frames - 1 - item.snap; // On the same sound.
        item.reversed = cmd.reversed;
        item.colour = cmd.colour;
    }
    void operator()(const SetRegionTimePitch& cmd) {
        auto& item = region(cmd.region);
        if (cmd.stretch < min_stretch || cmd.stretch > max_stretch || cmd.pitch < -max_region_pitch || cmd.pitch > max_region_pitch)
            throw Error(ErrorCode::invalid, "Stretch must be 25% to 400% and pitch -2400 to 2400 cents");
        const auto anchor = region_anchor(project, item);
        item.stretch = cmd.stretch;
        item.pitch = cmd.pitch;
        if (item.snap) item.start = start_for_anchor(project, item, anchor);
        // Fades keep their length in time and shrink only to fit.
        item.fade_in = std::min(item.fade_in, played_frames(item));
        item.fade_out = std::min(item.fade_out, played_frames(item) - item.fade_in);
    }
    void operator()(const SetRegionSpeed& cmd) {
        if (cmd.pitch < -max_region_pitch || cmd.pitch > max_region_pitch)
            throw Error(ErrorCode::invalid, "Pitch must be -2400 to 2400 cents");
        (*this)(SetRegionTimePitch{cmd.region, tape_stretch(cmd.pitch), cmd.pitch});
    }
    void operator()(const SetRegionSnap& cmd) {
        auto& item = region(cmd.region);
        if (cmd.snap >= item.frames) throw Error(ErrorCode::invalid, "The snap point must be inside the audio item");
        item.snap = cmd.snap;
    }
    // The item itself can begin earlier than its snap point, so its own check would accept some places past the end.
    static void anchor_place(Tick at) {
        if (at.value < 0 || at.value > max_tick) throw Error(ErrorCode::invalid, "The place is outside the project timeline");
    }
    void operator()(const PlaceAudioRegion& cmd) {
        anchor_place(cmd.at);
        auto& track = get(project.tracks, cmd.track);
        const auto& asset = region_asset(cmd.asset);
        if (!cmd.frames || cmd.offset >= asset.metadata.frames || cmd.frames > asset.metadata.frames - cmd.offset)
            throw Error(ErrorCode::invalid, "Audio region exceeds its asset, which has " + std::to_string(asset.metadata.frames) + " frames");
        if (cmd.snap >= cmd.frames) throw Error(ErrorCode::invalid, "The snap point must be inside the audio item");
        AudioRegion item{{allocate()}, cmd.asset, cmd.at, cmd.offset, cmd.frames};
        const auto id = item.id;
        track.regions.push_back(item);
        (*this)(SetRegionProperties{id, cmd.gain, false, cmd.reversed, 0});
        (*this)(SetRegionTimePitch{id, cmd.stretch, cmd.pitch});
        (*this)(SetRegionFades{id, cmd.fade_in, cmd.fade_out});
        auto& placed = region(id);
        placed.snap = cmd.snap;
        placed.start = start_for_anchor(project, placed, cmd.at);
    }
    void operator()(const AlignAudioRegion& cmd) {
        anchor_place(cmd.at);
        (*this)(MoveAudioRegion{cmd.region, cmd.track, start_for_anchor(project, region(cmd.region), cmd.at)});
    }
    void operator()(const DuplicateAudioRegion& cmd) {
        anchor_place(cmd.at);
        auto copy = region(cmd.region);
        copy.start = start_for_anchor(project, copy, cmd.at);
        copy.group = 0;
        auto& target = get(project.tracks, cmd.track);
        copy.id = {allocate()};
        target.regions.push_back(std::move(copy));
    }
    void operator()(const RepeatAudioRegion& cmd) {
        if (!cmd.count || cmd.count > max_batch) throw Error(ErrorCode::limit, "Repeat makes 1 to 1024 copies");
        if (cmd.step.value <= 0) throw Error(ErrorCode::invalid, "The step between copies must be above zero");
        Track* owner{};
        const auto original = region(cmd.region, &owner);
        const auto track = owner->id;
        const auto anchor = region_anchor(project, original).value;
        const std::int64_t count = cmd.count;
        if (cmd.step.value > (max_tick - anchor) / count) throw Error(ErrorCode::invalid, "The copies would end after the longest project");
        const auto last_pitch = original.pitch + count * cmd.pitch, last_gain = original.gain + count * cmd.gain;
        if (last_pitch < -max_region_pitch || last_pitch > max_region_pitch)
            throw Error(ErrorCode::invalid, "The last copy would be at " + std::to_string(last_pitch) + " cents. Items reach -2400 to 2400");
        if (last_gain < silent_gain || last_gain > max_gain)
            throw Error(ErrorCode::invalid, "The last copy would be at " + std::to_string(last_gain) + " centi-dB. Items reach " +
                        std::to_string(silent_gain) + " to " + std::to_string(max_gain));
        for (std::int64_t i = 1; i <= count; ++i) {
            (*this)(DuplicateAudioRegion{cmd.region, track, {anchor + i * cmd.step.value}});
            auto& copy = get(project.tracks, track).regions.back();
            copy.pitch += static_cast<int>(i * cmd.pitch);
            copy.gain += static_cast<int>(i * cmd.gain);
        }
    }
    void operator()(const SetRegionGroup& cmd) { region(cmd.region).group = cmd.group; }
    void operator()(const AddTake& cmd) {
        auto& item = region(cmd.region);
        region_asset(cmd.asset);
        if (item.takes.size() + 1 >= max_audio_takes) throw Error(ErrorCode::limit, "An item holds at most 16 takes");
        item.takes.push_back({cmd.asset, cmd.offset, 0});
        if (cmd.select) (*this)(SelectTake{cmd.region, static_cast<std::uint32_t>(item.takes.size())});
    }
    // All takes in order are the inactive ones with the active take inserted at position `take`.
    static std::vector<AudioTake> all_takes(const AudioRegion& item) {
        auto all = item.takes;
        all.insert(all.begin() + item.take, AudioTake{item.asset, item.offset, item.take_gain});
        return all;
    }
    static void install(AudioRegion& item, std::vector<AudioTake> all, std::uint32_t active) {
        item.asset = all[active].asset;
        item.offset = all[active].offset;
        item.take_gain = all[active].gain;
        all.erase(all.begin() + active);
        item.takes = std::move(all);
        item.take = active;
    }
    void operator()(const SelectTake& cmd) {
        auto& item = region(cmd.region);
        if (cmd.index > item.takes.size()) throw Error(ErrorCode::missing, "Audio take does not exist");
        install(item, all_takes(item), cmd.index);
    }
    void operator()(const RemoveTake& cmd) {
        auto& item = region(cmd.region);
        if (cmd.others) {
            item.takes.clear();
            item.take = 0;
            return;
        }
        if (cmd.index > item.takes.size()) throw Error(ErrorCode::missing, "Audio take does not exist");
        if (item.takes.empty()) throw Error(ErrorCode::invalid, "An item keeps at least one take");
        auto all = all_takes(item);
        all.erase(all.begin() + cmd.index);
        // Removing the active take activates the next one, or the previous one at the end.
        const auto active = cmd.index < item.take ? item.take - 1
                          : cmd.index == item.take ? std::min<std::uint32_t>(cmd.index, static_cast<std::uint32_t>(all.size() - 1))
                                                   : item.take;
        install(item, std::move(all), active);
    }
    void operator()(const SetTakeGain& cmd) {
        if (cmd.gain < silent_gain || cmd.gain > max_take_gain) throw Error(ErrorCode::invalid, "Invalid audio take gain");
        region(cmd.region).take_gain = cmd.gain;
    }
    void operator()(const SplitAudioRegion& cmd) {
        Track* owner{};
        auto& item = region(cmd.region, &owner);
        const auto& asset = region_asset(item.asset);
        const TempoIndex clock(project.tempos, asset.metadata.rate);
        if (cmd.at.value <= item.start.value) throw Error(ErrorCode::invalid, "Split position must be inside the region");
        // The cut falls on a played frame; the source window is divided behind it.
        const auto played_cut = clock.frame(cmd.at).value - clock.frame(item.start).value;
        const auto cut = source_frames(played_cut, item.stretch);
        if (cut == 0 || cut >= item.frames) throw Error(ErrorCode::invalid, "Split position must be inside the region");
        // The head keeps the fade-in and the tail the fade-out, each clipped to its part.
        AudioRegion tail = item;
        tail.id = {allocate()};
        tail.start = cmd.at;
        tail.offset = item.reversed ? item.offset : item.offset + cut;
        for (auto& take : tail.takes) if (!item.reversed) take.offset += cut;
        tail.frames = item.frames - cut;
        tail.snap = item.snap > cut ? item.snap - cut : 0;
        tail.fade_in = 0;
        tail.fade_out = std::min(item.fade_out, played_frames(tail));
        auto& head = region(cmd.region);
        // A reversed head plays the end of the source window.
        if (head.reversed) {
            for (auto& take : head.takes) take.offset += head.frames - cut;
            head.offset += head.frames - cut;
        }
        head.frames = cut;
        if (head.snap >= cut) head.snap = 0;
        head.fade_in = std::min(head.fade_in, played_frames(head));
        head.fade_out = 0;
        owner->regions.push_back(tail);
    }
    void operator()(const RemoveAudioRegion& cmd) {
        Track* owner{};
        region(cmd.region, &owner);
        erase(owner->regions, cmd.region);
    }
    void operator()(const GlueAudioRegions& cmd) {
        if (cmd.regions.empty() || cmd.regions.size() > max_batch)
            throw Error(ErrorCode::limit, "Glue takes between 1 and 1024 audio items");
        Track* track{};
        std::vector<AudioRegion> picked;
        for (const auto id : cmd.regions) {
            Track* owner{};
            const auto& item = region(id, &owner);
            if (track && owner != track) throw Error(ErrorCode::invalid, "Glued items must be on one track");
            if (std::ranges::find(picked, id, &AudioRegion::id) != picked.end())
                throw Error(ErrorCode::invalid, "Duplicate audio item");
            track = owner;
            picked.push_back(item);
        }
        if (!media.glue) throw Error(ErrorCode::invalid, "This client cannot render glued audio");
        const auto rendered = media.glue(project, picked);
        if (!rendered.content || rendered.content->metadata().frames == 0)
            throw Error(ErrorCode::invalid, "Glue produced no audio");
        const auto* source = find_asset(project, picked.front().asset);
        operator()(AdmitAudioAsset{(source ? source->name : std::string("Audio")) + " (glued)", rendered.content});
        for (const auto id : cmd.regions) erase(track->regions, id);
        track->regions.push_back({{allocate()}, created_assets.back(), rendered.start, 0, rendered.content->metadata().frames});
    }
    void operator()(const AddInstrumentFromItem& cmd) {
        Track* owner{};
        region(cmd.region, &owner);
        auto plan = plan_item_instrument(project, devices, {cmd.region, cmd.type, cmd.offset, cmd.frames, cmd.slices});
        const auto beside = owner->id, parent = owner->parent;
        const auto output = owner->output;
        std::size_t position = 1;
        for (const auto& track : project.tracks) {
            if (track.id == beside) break;
            position += track.parent == parent;
        }
        const TrackId added{allocate()};
        project.tracks.push_back({added, std::move(plan.name), {}, std::move(plan.instrument.state)});
        (*this)(MoveTrack{added, parent, position});
        get(project.tracks, added).output = output;
    }
    void operator()(const RenameTrack& cmd) { get(project.tracks, cmd.track).name = cmd.name; }
    void operator()(const AssignInstrument& cmd) {
        auto& track = get(project.tracks, cmd.track);
        const auto replacement = devices.defaults(cmd.type);
        const auto before = type_of(track.instrument);
        if (track.instrument.type != cmd.type || !devices.resolve(track.instrument)) {
            track.instrument = replacement;
            track.instrument_tags = {};
            sound_editor().change_lanes(track, before);
        }
    }
    void operator()(const RemoveInstrument& cmd) {
        auto& track = get(project.tracks, cmd.track);
        const auto before = type_of(track.instrument);
        track.instrument = audio_only_device;
        track.instrument_tags = {};
        sound_editor().change_lanes(track, before);
    }
    std::string type_of(const DeviceState& state) const {
        const auto* provider = state.type.empty() ? devices.resolve(state) : nullptr;
        return provider ? std::string(provider->id) : state.type;
    }
    SoundEditor sound_editor() {
        return {project, [this] { return allocate(); }, [this](const DeviceState& state) { return type_of(state); }};
    }
    static void write_parameter(DeviceState& candidate, const ParameterDescriptor& descriptor, const auto& cmd) {
        const auto value = cmd.quantity ? resolve_quantity(descriptor, *cmd.quantity) : cmd.value;
        validate_parameter(descriptor, value);
        const auto position = std::ranges::lower_bound(candidate.parameters, cmd.parameter, {}, &DeviceParameter::id);
        if (position != candidate.parameters.end() && position->id == cmd.parameter) position->value = value;
        else candidate.parameters.insert(position, {cmd.parameter, value});
    }
    void operator()(const SetDeviceParameter& cmd) {
        auto& instrument = get(project.tracks, cmd.track).instrument;
        auto candidate = devices.effective(instrument, deferred);
        if (!cmd.expected_type.empty() && candidate.type != cmd.expected_type)
            throw Error(ErrorCode::invalid, "Track has a different instrument type");
        write_parameter(candidate, devices.parameter(candidate, cmd.parameter), cmd);
        instrument = devices.effective(candidate, deferred);
        defer(cmd.track);
    }
    void operator()(const CheckpointDeviceState& cmd) {
        auto& current = get(project.tracks, cmd.track).instrument;
        if (current.type != cmd.state.type || current.schema != cmd.state.schema)
            throw Error(ErrorCode::conflict, "The checkpoint belongs to a different device");
        current = devices.effective(cmd.state);
    }
    struct AppliedPreset { std::string name; DeviceState state; };
    AppliedPreset preset_state(std::string_view id, const DeviceState& current, bool effect) {
        auto preset = devices.preset(id);
        if (preset.effect != effect || preset.state.type != current.type)
            throw Error(ErrorCode::conflict, "The preset \"" + preset.name + "\" belongs to another device: " + preset.state.type);
        preset.state.audio_bindings = current.audio_bindings;
        const auto* provider = effect ? devices.processor_effect(current.type) : devices.find(current.type);
        if (provider && provider->adopt) preset.state = provider->adopt(preset.state);
        for (const auto& sound : preset.sounds) {
            const auto asset = preset_sound(sound);
            if (!asset.value) continue;
            bind_audio(preset.state, effect ? devices.effect_audio_binding(preset.state, sound.binding)
                                            : devices.audio_binding(preset.state, sound.binding), asset);
        }
        return {std::move(preset.name), std::move(preset.state)};
    }
    // ADR-121: the sound as the project holds it, or a copy from the library. A sound that nobody has is reported and
    // leaves the slot's audio as it was, because the settings are useful without it.
    AudioAssetId preset_sound(const PresetSound& wanted) {
        const auto held = std::ranges::find_if(project.assets, [&](const AudioAsset& asset) { return asset.metadata.digest == wanted.sound; });
        if (held != project.assets.end()) return held->id;
        LibraryAudio sound;
        try { sound = read_library(wanted.sound); }
        catch (const Error& error) {
            if (error.code == ErrorCode::limit) throw;
            missing_sounds.push_back(wanted.name);
            return {};
        }
        (*this)(AdmitAudioAsset{wanted.name, std::move(sound.content)});
        return created_assets.back();
    }
    void operator()(const ApplyDevicePreset& cmd) {
        auto& track = get(project.tracks, cmd.track);
        auto preset = preset_state(cmd.preset, track.instrument, false);
        track.instrument = devices.effective(preset.state, deferred);
        track.instrument_tags.preset = {std::move(preset.name), settings_mark(track.instrument)};
        defer(cmd.track);
    }
    void operator()(const ApplyInsertPreset& cmd) {
        auto& slot = processor_slot(cmd.channel, cmd.slot);
        auto preset = preset_state(cmd.preset, slot.state, true);
        slot.state = devices.effective_effect(preset.state, deferred);
        slot.tags.preset = {std::move(preset.name), settings_mark(slot.state)};
        defer(cmd.channel, cmd.slot);
    }
    static DeviceTag label(const std::string& text, bool outdated, const DeviceState& state, int value = 0) {
        return {text, text.empty() || outdated ? SettingsMark{} : settings_mark(state, value)};
    }
    void operator()(const SetDeviceLabel& cmd) {
        auto& track = get(project.tracks, cmd.track);
        if (audio_only(track.instrument)) throw Error(ErrorCode::invalid, "This track has no instrument");
        track.instrument_tags.label = label(cmd.text, cmd.outdated, track.instrument);
    }
    void operator()(const SetInsertLabel& cmd) {
        auto& slot = slot_of(cmd.channel, cmd.slot);
        slot.tags.label = label(cmd.text, cmd.outdated, slot.state, slot.value);
    }
    void operator()(const ResetDeviceParameters& cmd) {
        auto& instrument = get(project.tracks, cmd.track).instrument;
        const auto* provider = devices.resolve(instrument);
        if (!provider) throw Error(ErrorCode::missing, "Instrument provider or state schema is unavailable");
        auto candidate = devices.effective(instrument, deferred);
        // What the provider keeps outside its parameters returns too, unless it is the state that sparse parameters
        // override, such as a plug-in's own. Audio stays bound.
        auto initial = devices.defaults(provider->id);
        candidate.parameters = std::move(initial.parameters);
        if (!provider->sparse_parameters) candidate.opaque = std::move(initial.opaque);
        instrument = devices.effective(candidate, deferred);
        defer(cmd.track);
    }
    // API-010: a provider-declared mutation is an ordinary device edit; its rules apply at the end of the batch.
    DeviceState mutate(const InstrumentProvider& provider, const DeviceState& state, std::string_view id,
                       std::string_view encoded) const {
        const auto& operation = provider_operation(provider, id);
        if (operation.kind != DeviceOperationKind::mutation)
            throw Error(ErrorCode::invalid, "Query operations do not change the project");
        const auto arguments = decode_operation_arguments(operation, encoded);
        const auto audio = operation.reads_audio ? resolve_device_audio(project, provider, state) : std::vector<ResolvedAudioAsset>{};
        return run_mutation(provider, operation, {state, audio, arguments});
    }
    void operator()(const InvokeDeviceOperation& cmd) {
        auto& instrument = get(project.tracks, cmd.track).instrument;
        const auto current = devices.effective(instrument, deferred);
        const auto* provider = devices.resolve(current);
        if (!provider) throw Error(ErrorCode::missing, "Instrument provider is unavailable");
        instrument = devices.effective(mutate(*provider, current, cmd.operation, cmd.arguments), deferred);
        defer(cmd.track);
    }
    void operator()(const InvokeInsertOperation& cmd) {
        auto& slot = processor_slot(cmd.channel, cmd.slot);
        const auto current = devices.effective_effect(slot.state, deferred);
        const auto* provider = devices.processor_effect(current.type);
        if (!provider) throw Error(ErrorCode::missing, "Effect provider is unavailable");
        slot.state = devices.effective_effect(mutate(*provider, current, cmd.operation, cmd.arguments), deferred);
        defer(cmd.channel, cmd.slot);
    }
    void operator()(const SetTrackGain& cmd) { get(project.tracks, cmd.track).mix.gain = cmd.gain; }
    void operator()(const SetTrackPan& cmd) { get(project.tracks, cmd.track).mix.pan = cmd.pan; }
    void operator()(const SetTrackInput& cmd) { get(project.tracks, cmd.track).input = cmd.input; }
    void operator()(const SetTrackPolarity& cmd) { get(project.tracks, cmd.track).mix.inverted = cmd.inverted; }
    void operator()(const AlignTrackPhase& cmd) {
        const auto found = find(project.tracks, cmd.track);
        if (found == project.tracks.end()) throw Error(ErrorCode::missing, "Track not found");
        if (cmd.reference == cmd.track || find(project.tracks, cmd.reference) == project.tracks.end())
            throw Error(ErrorCode::missing, "The reference track must be another existing track");
        if (cmd.start.value < 0 || cmd.end <= cmd.start || cmd.end.value > max_tick)
            throw Error(ErrorCode::invalid, "Choose a non-empty alignment range inside the project");
        auto& track = *found;
        struct Plan {
            AudioRegion* region{};
            Tick oldStart;
            std::uint64_t oldOffset{}, oldFrames{}, oldSnap{};
            std::vector<AudioTake> oldTakes;
            std::int64_t minOffset{}, maxTail{}, oldFrameStart{};
            bool fixedFrames{};
        };
        std::vector<AudioRegion*> targets;
        std::set<AudioRegionId> targetIds;
        for (auto& region : track.regions)
            if (region.start < cmd.end && cmd.start < region_end(project, region)) targets.push_back(&region);
        if (targets.empty()) throw Error(ErrorCode::missing, "There are no audio items of this track in the range to align");
        if (targets.size() > 1024) throw Error(ErrorCode::limit, "Align at most 1024 items at once");
        unsigned rate{};
        for (auto* region : targets) {
            if (region->stretch != unit_stretch || region->pitch != 0 || region->reversed)
                throw Error(ErrorCode::invalid, "Aligning refuses stretched, pitched or reversed items");
            const auto* active = find_asset(project, region->asset);
            if (!active) throw Error(ErrorCode::missing, "Audio asset does not exist");
            if (!rate) rate = active->metadata.rate;
            else if (rate != active->metadata.rate)
                throw Error(ErrorCode::invalid, "Aligning needs all items in the range to have the same sample rate");
            targetIds.insert(region->id);
        }
        TempoIndex clock(project.tempos, rate);
        std::vector<Plan> plans;
        plans.reserve(targets.size());
        for (auto* region : targets) {
            Plan plan;
            plan.region = region;
            plan.oldStart = region->start;
            plan.oldOffset = region->offset;
            plan.oldFrames = region->frames;
            plan.oldSnap = region->snap;
            plan.oldTakes = region->takes;
            plan.oldFrameStart = static_cast<std::int64_t>(clock.frame(region->start).value);
            std::vector<std::pair<AudioAssetId, std::uint64_t>> takes;
            takes.emplace_back(region->asset, region->offset);
            for (const auto& take : region->takes) takes.emplace_back(take.asset, take.offset);
            plan.minOffset = std::numeric_limits<std::int64_t>::max();
            plan.maxTail = std::numeric_limits<std::int64_t>::max();
            for (const auto& [assetId, offset] : takes) {
                const auto* asset = find_asset(project, assetId);
                if (!asset) throw Error(ErrorCode::missing, "Audio asset does not exist");
                if (asset->metadata.rate != rate || offset > asset->metadata.frames ||
                    region->frames > asset->metadata.frames - offset)
                    throw Error(ErrorCode::invalid, "A take exceeds its recording");
                plan.minOffset = std::min(plan.minOffset, static_cast<std::int64_t>(offset));
                plan.maxTail = std::min(plan.maxTail, static_cast<std::int64_t>(asset->metadata.frames - offset - region->frames));
            }
            plans.push_back(std::move(plan));
        }
        const auto contiguous = [&](const AudioRegion& before, const AudioRegion& after) {
            if (before.asset != after.asset || before.reversed || after.reversed || before.fade_out || after.fade_in) return false;
            return after.offset == before.offset + before.frames &&
                   clock.frame(after.start).value == clock.frame(before.start).value + before.frames;
        };
        const auto overlaps = [&](const AudioRegion& first, const AudioRegion& second) {
            return first.start < region_end(project, second) && second.start < region_end(project, first);
        };
        for (std::size_t i = 0; i < plans.size(); ++i) {
            if (plans[i].region->group) plans[i].fixedFrames = true;
            for (std::size_t j = 0; j < plans.size(); ++j) {
                if (i == j) continue;
                if (overlaps(*plans[i].region, *plans[j].region) || contiguous(*plans[i].region, *plans[j].region) ||
                    contiguous(*plans[j].region, *plans[i].region))
                    plans[i].fixedFrames = true;
            }
        }
        std::vector<std::pair<std::size_t, std::size_t>> chainPairs;
        for (std::size_t a = 0; a < plans.size(); ++a)
            for (std::size_t b = 0; b < plans.size(); ++b) {
                if (a == b) continue;
                if (contiguous(*plans[a].region, *plans[b].region)) chainPairs.emplace_back(a, b);
            }
        for (std::size_t a = 0; a < track.regions.size(); ++a)
            for (std::size_t b = 0; b < track.regions.size(); ++b) {
                if (a == b) continue;
                if (!contiguous(track.regions[a], track.regions[b])) continue;
                const bool firstTarget = targetIds.contains(track.regions[a].id);
                const bool secondTarget = targetIds.contains(track.regions[b].id);
                if (firstTarget != secondTarget)
                    throw Error(ErrorCode::invalid, "An item in the range is cut from the same recording as an item outside it; align them together");
            }
        for (auto* target : targets) {
            if (!target->group) continue;
            for (const auto& otherTrack : project.tracks)
                for (const auto& other : otherTrack.regions)
                    if (other.group == target->group && !targetIds.contains(other.id))
                        throw Error(ErrorCode::invalid, "Grouped items move together; ungroup them or align all of them in the range");
        }
        const auto shift = static_cast<std::int64_t>(cmd.shift_frames);
        std::set<std::int64_t> deltaTicks;
        const auto maxStartTick = max_tick - 1;
        const auto maxStartFrame = static_cast<std::int64_t>(clock.frame(Tick{maxStartTick}).value);
        for (const auto& plan : plans) {
            const auto ideal = plan.oldFrameStart + shift;
            if (ideal <= 0) deltaTicks.insert(-plan.oldStart.value);
            else if (ideal >= maxStartFrame) deltaTicks.insert(maxStartTick - plan.oldStart.value);
            else {
                auto tick = clock.tick(SampleFrame{static_cast<std::uint64_t>(ideal)}).value;
                if (tick >= max_tick) tick = maxStartTick;
                deltaTicks.insert(tick - plan.oldStart.value);
                if (tick + 1 < max_tick) deltaTicks.insert(tick + 1 - plan.oldStart.value);
            }
        }
        struct OptionPlan {
            Tick start{};
            std::int64_t frameShift{}, offsetDelta{};
            std::int64_t newFrameStart{};
            std::uint64_t offset{}, frames{}, snap{};
        };
        struct Edge {
            std::size_t plan{};
            bool atStart{};
            std::uint64_t frames{};
        };
        struct Option {
            std::int64_t deltaTick{};
            std::vector<OptionPlan> plans;
            std::uint64_t lostStart{}, lostEnd{}, lossFrames{};
            double lostPeakDb{-120.0};
            std::vector<Edge> edges;
        };
        const std::string noMaterial = "The recordings have no material left before or after the window for this alignment";
        auto geometry = [&](std::int64_t deltaTick, std::string& problem) -> std::optional<Option> {
            Option option;
            option.deltaTick = deltaTick;
            option.plans.resize(plans.size());
            for (std::size_t i = 0; i < plans.size(); ++i) {
                const auto& plan = plans[i];
                auto& cp = option.plans[i];
                const auto newStart = plan.oldStart.value + deltaTick;
                if (newStart < 0 || newStart >= max_tick) {
                    problem = noMaterial;
                    return std::nullopt;
                }
                cp.start = Tick{newStart};
                cp.newFrameStart = static_cast<std::int64_t>(clock.frame(cp.start).value);
                cp.frameShift = cp.newFrameStart - plan.oldFrameStart;
                cp.offsetDelta = cp.frameShift - shift;
                if (cp.offsetDelta < -plan.minOffset) {
                    problem = noMaterial;
                    return std::nullopt;
                }
                if (plan.fixedFrames) {
                    if (cp.offsetDelta > plan.maxTail) {
                        problem = noMaterial;
                        return std::nullopt;
                    }
                    cp.frames = plan.oldFrames;
                } else if (cp.offsetDelta > 0) {
                    if (static_cast<std::uint64_t>(cp.offsetDelta) >= plan.oldFrames) {
                        problem = "Aligning would leave no frames of the item";
                        return std::nullopt;
                    }
                    cp.frames = plan.oldFrames - static_cast<std::uint64_t>(cp.offsetDelta);
                } else {
                    cp.frames = plan.oldFrames;
                }
                if (cp.offsetDelta >= 0) {
                    cp.offset = plan.oldOffset + static_cast<std::uint64_t>(cp.offsetDelta);
                } else {
                    const auto drop = static_cast<std::uint64_t>(-cp.offsetDelta);
                    if (drop > plan.oldOffset) {
                        problem = noMaterial;
                        return std::nullopt;
                    }
                    cp.offset = plan.oldOffset - drop;
                }
                const auto& region = *plan.region;
                if (region.fade_in > cp.frames || region.fade_out > cp.frames - region.fade_in) {
                    problem = "The shortened item is too short for its fades";
                    return std::nullopt;
                }
                if (plan.oldSnap == 0) {
                    cp.snap = 0;
                } else {
                    const auto shifted = static_cast<std::int64_t>(plan.oldSnap) - cp.offsetDelta;
                    if (shifted < 0 || static_cast<std::uint64_t>(shifted) >= cp.frames) {
                        problem = "The snap point would fall outside the shifted window";
                        return std::nullopt;
                    }
                    cp.snap = static_cast<std::uint64_t>(shifted);
                }
            }
            for (const auto& [a, b] : chainPairs) {
                const auto& first = option.plans[a];
                const auto& second = option.plans[b];
                if (second.offset != first.offset + first.frames ||
                    clock.frame(second.start).value != clock.frame(first.start).value + first.frames) {
                    problem = "The tick grid would break the continuity of items cut from one recording";
                    return std::nullopt;
                }
            }
            for (std::size_t i = 0; i < plans.size(); ++i) {
                for (std::size_t j = i + 1; j < plans.size(); ++j) {
                    if (!overlaps(*plans[i].region, *plans[j].region)) continue;
                    const auto oldOverlap = std::min(plans[i].oldFrameStart + static_cast<std::int64_t>(plans[i].oldFrames),
                                                     plans[j].oldFrameStart + static_cast<std::int64_t>(plans[j].oldFrames)) -
                                            std::max(plans[i].oldFrameStart, plans[j].oldFrameStart);
                    const auto newOverlap = std::min(option.plans[i].newFrameStart + static_cast<std::int64_t>(option.plans[i].frames),
                                                     option.plans[j].newFrameStart + static_cast<std::int64_t>(option.plans[j].frames)) -
                                            std::max(option.plans[i].newFrameStart, option.plans[j].newFrameStart);
                    if (oldOverlap != newOverlap) {
                        problem = "The tick grid would change an overlap or crossfade between items";
                        return std::nullopt;
                    }
                }
            }
            for (std::size_t i = 0; i < plans.size(); ++i) {
                const auto& cp = option.plans[i];
                const auto endFrame = static_cast<std::uint64_t>(cp.newFrameStart) + cp.frames;
                auto endTick = clock.tick(SampleFrame{endFrame});
                if (clock.frame(endTick).value < endFrame && endTick.value < max_tick) ++endTick.value;
                for (const auto& other : track.regions) {
                    if (targetIds.contains(other.id)) continue;
                    if (cp.start < region_end(project, other) && other.start < endTick) {
                        problem = "An item in the range overlaps or crossfades with an item outside it; align the whole track";
                        return std::nullopt;
                    }
                }
            }
            option.lostStart = option.lostEnd = option.lossFrames = 0;
            for (std::size_t i = 0; i < plans.size(); ++i) {
                const auto delta = option.plans[i].offsetDelta;
                if (delta > 0) {
                    const auto lost = static_cast<std::uint64_t>(delta);
                    bool covered = false;
                    for (std::size_t j = 0; j < plans.size() && !covered; ++j) {
                        if (j == i) continue;
                        if (!contiguous(*plans[j].region, *plans[i].region)) continue;
                        const auto& previous = option.plans[j];
                        const auto dropStart = plans[i].oldOffset;
                        const auto dropEnd = dropStart + lost;
                        if (previous.offset <= dropStart && previous.offset + previous.frames >= dropEnd) covered = true;
                    }
                    if (!covered) {
                        option.lostStart += lost;
                        option.edges.push_back({i, true, lost});
                    }
                } else if (delta < 0) {
                    const auto lost = static_cast<std::uint64_t>(-delta);
                    bool covered = false;
                    for (std::size_t j = 0; j < plans.size() && !covered; ++j) {
                        if (j == i) continue;
                        if (!contiguous(*plans[i].region, *plans[j].region)) continue;
                        const auto& next = option.plans[j];
                        const auto dropStart = plans[i].oldOffset + plans[i].oldFrames - lost;
                        const auto dropEnd = plans[i].oldOffset + plans[i].oldFrames;
                        if (next.offset <= dropStart && next.offset + next.frames >= dropEnd) covered = true;
                    }
                    if (!covered) {
                        option.lostEnd += lost;
                        option.edges.push_back({i, false, lost});
                    }
                }
            }
            option.lossFrames = option.lostStart + option.lostEnd;
            return option;
        };
        std::vector<Option> options;
        std::string geometryProblem = noMaterial;
        for (const auto deltaTick : deltaTicks) {
            std::string problem;
            if (auto option = geometry(deltaTick, problem)) options.push_back(std::move(*option));
            else if (problem != noMaterial) geometryProblem = problem;
        }
        if (options.empty()) throw Error(ErrorCode::invalid, geometryProblem);
        std::ranges::stable_sort(options, [](const Option& first, const Option& second) {
            if (first.lossFrames != second.lossFrames) return first.lossFrames < second.lossFrames;
            if (std::abs(first.deltaTick) != std::abs(second.deltaTick)) return std::abs(first.deltaTick) < std::abs(second.deltaTick);
            return first.deltaTick < second.deltaTick;
        });
        const auto lossLimit = std::pow(10.0, align_loss_peak_limit_dbfs / 20.0);
        std::optional<Option> chosen;
        bool haveSoundError = false, soundAtStart = false;
        double soundPeakDb = -120.0;
        std::string missingProblem;
        for (auto& option : options) {
            bool missing = false;
            double peak = 0;
            for (const auto& edge : option.edges) {
                const auto& plan = plans[edge.plan];
                double edgePeak = 0;
                const auto scan = [&](AudioAssetId assetId, std::uint64_t takeOffset) {
                    const auto* asset = find_asset(project, assetId);
                    if (!asset || !asset->content) {
                        missing = true;
                        return;
                    }
                    const auto& content = *asset->content;
                    const auto& media = content.metadata();
                    const auto samples = content.samples();
                    const auto channels = media.channels;
                    const auto first = edge.atStart ? takeOffset : takeOffset + plan.oldFrames - edge.frames;
                    for (std::uint64_t frame = 0; frame < edge.frames; ++frame) {
                        const auto source = first + frame;
                        if (source >= media.frames) break;
                        for (unsigned channel = 0; channel < channels; ++channel)
                            edgePeak = std::max(edgePeak, std::abs(static_cast<double>(samples[static_cast<std::size_t>(source) * channels + channel])));
                    }
                };
                scan(plan.region->asset, plan.oldOffset);
                for (const auto& take : plan.oldTakes) scan(take.asset, take.offset);
                if (missing) break;
                peak = std::max(peak, edgePeak);
                if (edgePeak > lossLimit && !haveSoundError) {
                    haveSoundError = true;
                    soundAtStart = edge.atStart;
                    soundPeakDb = edgePeak > 0 ? std::max(-120.0, 20.0 * std::log10(edgePeak)) : -120.0;
                }
            }
            if (missing) {
                if (missingProblem.empty())
                    missingProblem = "Cannot check the edge of the recording while its audio is unavailable; restore it first";
                continue;
            }
            const auto peakDb = peak > 0 ? std::max(-120.0, 20.0 * std::log10(peak)) : -120.0;
            if (peak > lossLimit) continue;
            option.lostPeakDb = peakDb;
            chosen = option;
            break;
        }
        if (!chosen) {
            if (haveSoundError) {
                const auto where = soundAtStart ? "start" : "end";
                std::ostringstream message;
                message.imbue(std::locale::classic());
                message << "Aligning would cut sound at the " << where << " of the recording (peak " << std::fixed
                        << std::setprecision(1) << soundPeakDb << " dBFS, above the "
                        << align_loss_peak_limit_dbfs << " dBFS limit); keep the " << where
                        << ", trim it first or reduce the shift";
                throw Error(ErrorCode::invalid, message.str());
            }
            if (!missingProblem.empty()) throw Error(ErrorCode::missing, missingProblem);
            throw Error(ErrorCode::invalid, "The recordings have no material left before or after the window for this alignment");
        }
        auto& option = *chosen;
        for (std::size_t i = 0; i < plans.size(); ++i) {
            auto& plan = plans[i];
            auto& cp = option.plans[i];
            auto& region = *plan.region;
            region.start = cp.start;
            region.offset = cp.offset;
            region.frames = cp.frames;
            region.snap = cp.snap;
            for (std::size_t t = 0; t < region.takes.size(); ++t) {
                const auto old = static_cast<std::int64_t>(plan.oldTakes[t].offset);
                const auto next = old + cp.offsetDelta;
                if (next < 0) throw Error(ErrorCode::invalid, "A take has no material for this alignment");
                region.takes[t].offset = static_cast<std::uint64_t>(next);
            }
        }
        alignments.push_back({cmd.track, plans.size(), option.lostStart, option.lostEnd, option.lostPeakDb});
    }
    void operator()(const SetTrackMute& cmd) { get(project.tracks, cmd.track).mix.mute = cmd.mute; }
    void operator()(const SetTrackSolo& cmd) { get(project.tracks, cmd.track).mix.solo = cmd.solo; }
    // Effects that listened to a removed channel, or played its notes, return to their own.
    void release_key(std::uint64_t channel) {
        const auto release = [channel](std::vector<Insert>& inserts) {
            for (auto& insert : inserts) {
                if (insert.key.channel == channel) insert.key = {};
                if (insert.notes.value == channel) insert.notes = {};
            }
        };
        for (auto& track : project.tracks) release(track.inserts);
        for (auto& group : project.groups) release(group.inserts);
        release(project.master_inserts);
        edit_waiting_sounds(project, [&](std::uint64_t, SoundContent& content) {
            auto released = content.inserts;
            release(released);
            const bool changed = released != content.inserts;
            content.inserts = std::move(released);
            return changed;
        });
    }
    std::vector<Insert>& chain(std::uint64_t channel) {
        if (channel == 0) return project.master_inserts; // Channel 0 addresses the master bus.
        for (auto& group : project.groups) if (group.id.value == channel) return group.inserts;
        return get(project.tracks, TrackId{channel}).inserts;
    }
    Insert& slot_of(std::uint64_t channel, SlotId id) {
        auto& inserts = chain(channel);
        if (const auto found = find(inserts, id); found != inserts.end()) return *found;
        refuse_missing(project, id.value, "Entity does not exist");
    }
    void check_effect(std::string_view type, int value) const {
        const auto* effect = devices.effect(type);
        if (!effect) {
            if (devices.processor_effect(type)) throw Error(ErrorCode::invalid, "This effect has no scalar control. Set its parameters instead");
            throw Error(ErrorCode::missing, "Unavailable effect");
        }
        effect->checked_kernel(value);
    }
    Insert& processor_slot(std::uint64_t channel, SlotId id) {
        auto& slot = slot_of(channel, id);
        if (slot.state.type.empty()) throw Error(ErrorCode::invalid, "This insert has no device parameters");
        return slot;
    }
    void operator()(const AddGroup& cmd) { project.groups.push_back({{allocate()}, cmd.name}); }
    void operator()(const RemoveGroup& cmd) {
        auto name = get(project.groups, cmd.group).name;
        erase(project.groups, cmd.group);
        release_key(cmd.group.value);
        std::erase_if(project.sounds, [&](const SoundPart& sound) { return sound.channel == cmd.group.value; });
        // Nobody sees the routing of a sound that waits, so it does not keep a group. It plays into the master instead.
        edit_waiting_sounds(project, [&](std::uint64_t, SoundContent& content) {
            const bool routed = content.output == cmd.group;
            if (routed) content.output = {};
            return std::erase_if(content.sends, [&](const Send& send) { return send.destination == cmd.group; }) || routed;
        });
        drop_unused_variants();
        trace.groups.push_back({cmd.group, std::move(name), trace.command}); // Tracks can move away later in the batch.
    }
    void operator()(const SetGroupGain& cmd) { get(project.groups, cmd.group).gain = cmd.gain; }
    void operator()(const SetOutput& cmd) { get(project.tracks, cmd.track).output = cmd.destination; }
    void operator()(const SetSend& cmd) {
        auto& track = get(project.tracks, cmd.track);
        const auto existing = std::ranges::find(track.sends, cmd.destination, &Send::destination);
        if (existing != track.sends.end()) existing->gain = cmd.gain;
        else if (track.sends.size() > 1)
            throw Error(ErrorCode::invalid, "This track has several sends. Use routing.add-send, routing.set-send-destination or routing.remove-send");
        else if (!cmd.destination.value) track.sends.clear();
        else if (track.sends.empty()) track.sends.push_back({{allocate()}, cmd.destination, cmd.gain});
        else {
            track.sends.front().destination = cmd.destination;
            track.sends.front().gain = cmd.gain;
        }
    }
    void operator()(const AddSend& cmd) {
        auto& sends = get(project.tracks, cmd.track).sends;
        if (sends.size() >= max_sends) throw Error(ErrorCode::limit, "A track has at most 8 sends");
        sends.push_back({{allocate()}, cmd.destination, cmd.gain, cmd.pre});
    }
    Track& send_owner(SendId id) {
        for (auto& track : project.tracks)
            if (std::ranges::find(track.sends, id, &Send::id) != track.sends.end()) return track;
        refuse_missing(project, id.value, "Send does not exist");
    }
    void operator()(const RemoveSend& cmd) { erase(send_owner(cmd.send).sends, cmd.send); }
    void operator()(const SetSendGain& cmd) { get(send_owner(cmd.send).sends, cmd.send).gain = cmd.gain; }
    void operator()(const SetSendDestination& cmd) { get(send_owner(cmd.send).sends, cmd.send).destination = cmd.destination; }
    void operator()(const SetSendPre& cmd) { get(send_owner(cmd.send).sends, cmd.send).pre = cmd.pre; }
    void operator()(const SetSendEnabled& cmd) { get(send_owner(cmd.send).sends, cmd.send).enabled = cmd.enabled; }
    void operator()(const AddInsert& cmd) {
        if (devices.processor_effect(cmd.type)) {
            if (cmd.value != 0) throw Error(ErrorCode::invalid, "Processor effects take no scalar value");
            auto state = devices.effective_effect(devices.effect_defaults(cmd.type));
            chain(cmd.channel).push_back({{allocate()}, cmd.type, 0, false, std::move(state)});
            return;
        }
        check_effect(cmd.type, cmd.value);
        chain(cmd.channel).push_back({{allocate()}, cmd.type, cmd.value});
    }
    void operator()(const SetInsertParameter& cmd) {
        auto& slot = processor_slot(cmd.channel, cmd.slot);
        auto candidate = devices.effective_effect(slot.state, deferred);
        write_parameter(candidate, devices.effect_parameter(candidate, cmd.parameter), cmd);
        slot.state = devices.effective_effect(candidate, deferred);
        defer(cmd.channel, cmd.slot);
    }
    void operator()(const CheckpointInsertState& cmd) {
        auto& slot = processor_slot(cmd.channel, cmd.slot);
        if (slot.state.type != cmd.state.type || slot.state.schema != cmd.state.schema)
            throw Error(ErrorCode::conflict, "The checkpoint belongs to a different effect");
        slot.state = devices.effective_effect(cmd.state);
    }
    std::vector<Automation>& automation(std::uint64_t channel) {
        if (channel == 0) return project.master_automation;
        for (auto& group : project.groups) if (group.id.value == channel) return group.automation;
        return get(project.tracks, TrackId{channel}).automation;
    }
    void operator()(const RemoveInsert& cmd) {
        slot_of(cmd.channel, cmd.slot);
        erase(chain(cmd.channel), cmd.slot);
        std::erase_if(automation(cmd.channel), [&](const Automation& lane) { return lane.slot == cmd.slot; });
    }
    std::pair<int, int> automation_target_range(std::uint64_t channel, SlotId slot, const std::string& parameter) {
        const auto& slots = chain(channel);
        const bool track = channel != 0 && std::ranges::none_of(project.groups, [&](const Group& g) { return g.id.value == channel; });
        const auto range = automation_range(slots, track, Automation{slot, parameter, {}});
        if (!range) throw Error(ErrorCode::invalid, "This channel has no such automatable parameter");
        if (const auto id = instrument_parameter(slot, parameter); !id.empty()) {
            const auto& instrument = get(project.tracks, TrackId{channel}).instrument;
            if (audio_only(instrument)) throw Error(ErrorCode::invalid, "This track has no instrument");
            const auto* provider = devices.resolve(instrument);
            if (!provider) return *range;
            const auto found = std::ranges::find(provider->parameters, id, &ParameterDescriptor::id);
            if (found == provider->parameters.end() || !automatable_instrument_parameter(*provider, *found))
                throw Error(ErrorCode::invalid, "This instrument parameter is not automatable");
            return {automation_encode(*found, found->minimum), automation_encode(*found, found->maximum)};
        }
        if (slot.value != 0) {
            // DEVICE-001: a registered effect accepts lanes only for parameters its discovery marks automatable.
            const auto& insert = *std::ranges::find(slots, slot, &Insert::id);
            if (const auto* provider = devices.processor_effect(insert.state.type)) {
                const auto found = std::ranges::find(provider->parameters, std::string_view(parameter), &ParameterDescriptor::id);
                if (found == provider->parameters.end() || found->kind != ParameterKind::continuous || !found->automatable)
                    throw Error(ErrorCode::invalid, "This effect parameter is not automatable");
                return {automation_encode(*found, found->minimum), automation_encode(*found, found->maximum)};
            }
            return {0, automation_normalized};
        }
        return *range;
    }
    static void check_automation_points(std::span<const AutomationPoint> points, std::pair<int, int> range,
                                        Tick min_tick, Tick limit_tick) {
        Tick previous{min_tick.value - 1};
        for (const auto& point : points) {
            if (point.at.value <= previous.value || point.at.value < min_tick.value || point.at.value >= limit_tick.value)
                throw Error(ErrorCode::invalid, "Automation points must be ordered ticks within the target range");
            if (point.value < range.first || point.value > range.second)
                throw Error(ErrorCode::invalid, "Automation value out of range");
            if (std::abs(point.curve) > automation_curve_limit)
                throw Error(ErrorCode::invalid, "Automation curves go from -100 to 100");
            previous = point.at;
        }
    }
    // The provider's description of a lane target, or null for the channel mixer and for unavailable devices.
    const ParameterDescriptor* target_descriptor(std::uint64_t channel, SlotId slot, std::string_view parameter) {
        const InstrumentProvider* provider{};
        if (const auto id = instrument_parameter(slot, parameter); !id.empty()) {
            provider = devices.resolve(get(project.tracks, TrackId{channel}).instrument);
            parameter = id;
        } else if (slot.value != 0) provider = devices.processor_effect(slot_of(channel, slot).state.type);
        if (!provider) return nullptr;
        const auto found = std::ranges::find(provider->parameters, parameter, &ParameterDescriptor::id);
        return found == provider->parameters.end() ? nullptr : &*found;
    }
    // The command with every quantity turned into the lane's integer value.
    template<class Edit> Edit resolve_points(Edit cmd) {
        if (cmd.quantities.empty()) return cmd;
        automation_target_range(cmd.channel, cmd.slot, cmd.parameter);
        constexpr ParameterDescriptor gain{"gain", "Gain", "dB", ParameterKind::continuous,
                                           silent_gain / 100.0, max_gain / 100.0, 0.01, 0.0};
        const bool level = cmd.slot.value == 0 && cmd.parameter == "gain";
        const auto* descriptor = level ? &gain : target_descriptor(cmd.channel, cmd.slot, cmd.parameter);
        if (!descriptor) throw Error(ErrorCode::invalid, "This automation target takes no unit");
        for (const auto& item : cmd.quantities) {
            const auto value = std::visit([](auto number) { return static_cast<double>(number); },
                                          resolve_quantity(*descriptor, item.quantity));
            cmd.points.at(item.index).value = level ? static_cast<int>(std::lround(value * 100)) : automation_encode(*descriptor, value);
        }
        cmd.quantities.clear();
        return cmd;
    }
    void operator()(const SetAutomation& original) {
        const auto cmd = resolve_points(original);
        auto& lanes = automation(cmd.channel);
        const auto existing = std::ranges::find_if(lanes, [&](const Automation& lane) {
            return lane.slot == cmd.slot && lane.parameter == cmd.parameter;
        });
        if (cmd.points.empty()) {
            if (existing == lanes.end()) throw Error(ErrorCode::missing, "No such automation lane");
            lanes.erase(existing);
            return;
        }
        const auto range = automation_target_range(cmd.channel, cmd.slot, cmd.parameter);
        check_automation_points(cmd.points, range, Tick{0}, Tick{max_tick});
        Automation lane{cmd.slot, cmd.parameter, cmd.points};
        if (existing != lanes.end()) *existing = std::move(lane);
        else lanes.push_back(std::move(lane));
    }
    void operator()(const AddAutomationPoints& original) {
        const auto cmd = resolve_points(original);
        if (cmd.points.empty()) throw Error(ErrorCode::invalid, "Add automation points requires at least one point");
        const auto range = automation_target_range(cmd.channel, cmd.slot, cmd.parameter);
        check_automation_points(cmd.points, range, Tick{0}, Tick{max_tick});
        auto& lanes = automation(cmd.channel);
        const auto existing = std::ranges::find_if(lanes, [&](const Automation& lane) {
            return lane.slot == cmd.slot && lane.parameter == cmd.parameter;
        });
        if (existing == lanes.end()) {
            lanes.push_back(Automation{cmd.slot, cmd.parameter, cmd.points});
            return;
        }
        std::vector<AutomationPoint> merged;
        merged.reserve(existing->points.size() + cmd.points.size());
        auto a = existing->points.begin();
        auto b = cmd.points.begin();
        while (a != existing->points.end() && b != cmd.points.end()) {
            if (a->at.value < b->at.value) merged.push_back(*a++);
            else if (b->at.value < a->at.value) merged.push_back(*b++);
            else { merged.push_back(*b++); ++a; }
        }
        merged.insert(merged.end(), a, existing->points.end());
        merged.insert(merged.end(), b, cmd.points.end());
        existing->points = std::move(merged);
    }
    void replace_automation_range(std::uint64_t channel, SlotId slot, const std::string& parameter,
                                  Tick start, Tick end, std::span<const AutomationPoint> points) {
        const auto range = automation_target_range(channel, slot, parameter);
        if (start.value < 0 || start.value >= end.value || end.value > max_tick)
            throw Error(ErrorCode::invalid, "Automation range requires 0 <= start < end <= max_tick");
        check_automation_points(points, range, start, end);
        auto& lanes = automation(channel);
        const auto existing = std::ranges::find_if(lanes, [&](const Automation& lane) {
            return lane.slot == slot && lane.parameter == parameter;
        });
        if (existing == lanes.end()) {
            if (!points.empty()) lanes.push_back(Automation{slot, parameter, {points.begin(), points.end()}});
            return;
        }
        const auto first = std::ranges::lower_bound(existing->points, start.value, {}, [](const AutomationPoint& p) { return p.at.value; });
        const auto last = std::ranges::lower_bound(existing->points, end.value, {}, [](const AutomationPoint& p) { return p.at.value; });
        std::vector<AutomationPoint> updated;
        updated.reserve(static_cast<std::size_t>(first - existing->points.begin()) + points.size() +
                        static_cast<std::size_t>(existing->points.end() - last));
        updated.insert(updated.end(), existing->points.begin(), first);
        updated.insert(updated.end(), points.begin(), points.end());
        updated.insert(updated.end(), last, existing->points.end());
        if (updated.empty()) lanes.erase(existing);
        else existing->points = std::move(updated);
    }
    void operator()(const ReplaceAutomationRange& original) {
        const auto cmd = resolve_points(original);
        replace_automation_range(cmd.channel, cmd.slot, cmd.parameter, cmd.start, cmd.end, cmd.points);
    }
    void operator()(const RemoveAutomationRange& cmd) {
        replace_automation_range(cmd.channel, cmd.slot, cmd.parameter, cmd.start, cmd.end, {});
    }
    // The lane at `at` as a point: its value there and the curve of what remains of the segment. The part of
    // the segment before `at` keeps `before`, its share of the curve.
    AutomationCut cut_automation(std::uint64_t channel, const Automation& lane, Tick at) {
        auto scale = ParameterScale::linear;
        double low = 0, high = 1;
        if (const auto* descriptor = target_descriptor(channel, lane.slot, lane.parameter)) {
            scale = descriptor->scale;
            low = automation_encode(*descriptor, descriptor->minimum);
            high = automation_encode(*descriptor, descriptor->maximum);
        }
        return cut_points(lane.points, at, scale, low, high);
    }
    void write_control(SourceId id, unsigned control, Tick start, Tick end, std::span<const AutomationPoint> points, bool units) {
        auto& target = source(id);
        if (units) throw Error(ErrorCode::invalid, "MIDI controls take plain MIDI values without a unit");
        if (start.value < 0 || start >= end || end > target.length)
            throw Error(ErrorCode::invalid, "The range must fit in the MIDI source");
        check_automation_points(points, control_range(control), start, end);
        auto lane = std::ranges::lower_bound(target.controls, control, {}, &ControlLane::control);
        if (lane == target.controls.end() || lane->control != control) {
            if (points.empty()) return;
            lane = target.controls.insert(lane, {control, {}});
        }
        std::erase_if(lane->points, [&](const AutomationPoint& point) { return point.at >= start && point.at < end; });
        const auto position = std::ranges::lower_bound(lane->points, start, {}, &AutomationPoint::at);
        lane->points.insert(position, points.begin(), points.end());
        if (lane->points.empty()) target.controls.erase(lane);
    }
    void operator()(const SetSourceControl& cmd) {
        const auto& target = source(cmd.source);
        if (cmd.points.empty() && std::ranges::find(target.controls, cmd.control, &ControlLane::control) == target.controls.end())
            throw Error(ErrorCode::missing, "No such MIDI control lane");
        write_control(cmd.source, cmd.control, {}, target.length, cmd.points, !cmd.quantities.empty());
    }
    void operator()(const ReplaceSourceControlRange& cmd) {
        write_control(cmd.source, cmd.control, cmd.start, cmd.end, cmd.points, !cmd.quantities.empty());
    }
    void operator()(const RepeatAutomationRange& cmd) {
        automation_target_range(cmd.channel, cmd.slot, cmd.parameter);
        const auto length = cmd.end.value - cmd.start.value;
        if (cmd.start.value < 0 || length <= 0 || cmd.times < 1 || cmd.times > max_automation_points ||
            cmd.end.value > max_tick - 1 - length * static_cast<std::int64_t>(cmd.times))
            throw Error(ErrorCode::invalid, "A repeat needs start < end, at least one copy and room before the end of the timeline");
        auto& lanes = automation(cmd.channel);
        const auto lane = std::ranges::find_if(lanes, [&](const Automation& item) {
            return item.slot == cmd.slot && item.parameter == cmd.parameter;
        });
        if (lane == lanes.end()) throw Error(ErrorCode::missing, "No such automation lane");
        const auto& points = lane->points;
        const auto at = [&](std::int64_t tick) {
            return std::ranges::lower_bound(points, tick, {}, [](const AutomationPoint& p) { return p.at.value; });
        };
        // One pass: the points inside the range, from its start to a closing value just before its end.
        const auto head = cut_automation(cmd.channel, *lane, cmd.start).point;
        std::vector<AutomationPoint> pass(at(cmd.start.value), at(cmd.end.value));
        if (pass.empty() || pass.front().at != cmd.start) pass.insert(pass.begin(), head);
        const auto closing = at(cmd.end.value);
        // A range that ends on the value it starts with joins its copies without a step.
        const bool seamless = closing != points.end() && closing->at == cmd.end && closing->value == head.value;
        if (!seamless) {
            const auto last = cut_automation(cmd.channel, *lane, {cmd.end.value - 1}).point;
            auto& from = pass.back();
            const auto share = closing == points.end() ? 0 : static_cast<double>(last.at.value - from.at.value) /
                                                                 static_cast<double>(closing->at.value - from.at.value);
            const bool level = from.value == last.value && last.value == head.value;
            const bool cut = !level && from.at != last.at;
            from.curve = cut ? static_cast<int>(std::lround(from.curve * share)) : 0;
            if (cut) pass.push_back({last.at, last.value});
        }
        const auto finish = cmd.end.value + length * static_cast<std::int64_t>(cmd.times);
        const auto after = at(finish);
        if (points.size() + pass.size() * (std::size_t{cmd.times} + 1) > 2 * max_automation_points)
            throw Error(ErrorCode::limit, "Too much automation");
        std::vector<AutomationPoint> updated(points.begin(), at(cmd.start.value));
        // The range itself keeps its shape too, now that a copy follows it instead of the old points.
        for (std::uint32_t copy = 0; copy <= cmd.times; ++copy)
            for (auto point : pass) {
                point.at.value += length * copy;
                updated.push_back(point);
            }
        // The lane goes on after the copies as it did before.
        if (seamless && (after == points.end() || after->at.value != finish))
            updated.push_back({{finish}, head.value, after == points.end() ? 0 : cut_automation(cmd.channel, *lane, {finish}).point.curve});
        else if (after != points.end() && after->at.value != finish)
            updated.push_back(cut_automation(cmd.channel, *lane, {finish}).point);
        updated.insert(updated.end(), after, points.end());
        // A segment that reached into the range now ends on the inserted start point.
        const auto before = at(cmd.start.value);
        if (before != points.begin() && (before == points.end() || before->at != cmd.start))
            updated[static_cast<std::size_t>(before - points.begin()) - 1].curve =
                cut_automation(cmd.channel, *lane, cmd.start).before;
        lane->points = std::move(updated);
    }
    void operator()(const MoveInsert& cmd) {
        auto& slots = chain(cmd.channel);
        if (cmd.position >= slots.size()) throw Error(ErrorCode::invalid, "Invalid insert position");
        auto slot = get(slots, cmd.slot);
        erase(slots, cmd.slot);
        slots.insert(slots.begin() + cmd.position, std::move(slot));
    }
    void operator()(const BypassInsert& cmd) {
        auto& slot = slot_of(cmd.channel, cmd.slot);
        if (!cmd.bypass && devices.effect(slot.type)) check_effect(slot.type, slot.value);
        slot.bypass = cmd.bypass;
    }
    void operator()(const BypassEffects& cmd) {
        if (!cmd.channel) {
            project.master_effects_bypass = cmd.bypass;
            return;
        }
        const auto group = std::ranges::find(project.groups, GroupId{cmd.channel}, &Group::id);
        (group != project.groups.end() ? group->effects_bypass : get(project.tracks, TrackId{cmd.channel}).effects_bypass) = cmd.bypass;
    }
    void operator()(const SetInsertKey& cmd) {
        auto& slot = processor_slot(cmd.channel, cmd.slot);
        if (!cmd.key.channel) {
            slot.key = {};
            return;
        }
        const auto* provider = devices.processor_effect(slot.type);
        if (!provider) throw Error(ErrorCode::missing, "Effect provider is unavailable");
        if (!provider->key_input) throw Error(ErrorCode::invalid, "This effect has no key input");
        slot.key = cmd.key;
    }
    void operator()(const SetInsertNotes& cmd) {
        auto& slot = processor_slot(cmd.channel, cmd.slot);
        if (!cmd.source.value) {
            slot.notes = {};
            return;
        }
        const auto* provider = devices.processor_effect(slot.type);
        if (!provider) throw Error(ErrorCode::missing, "Effect provider is unavailable");
        if (!provider->note_input) throw Error(ErrorCode::invalid, "This effect does not take notes");
        slot.notes = get(project.tracks, cmd.source).id;
    }
    void operator()(const SetInsert& cmd) {
        auto& slot = slot_of(cmd.channel, cmd.slot);
        check_effect(slot.type, cmd.value);
        slot.value = cmd.value;
    }
    void operator()(const SetMasterGain& cmd) { project.master_gain = cmd.gain; }
    void operator()(const AdmitAudioAsset& cmd) {
        require_capacity();
        if (!cmd.content) throw Error(ErrorCode::invalid, "Import requires validated audio content");
        if (project.assets.size() >= max_audio_assets || project.next_asset_id > max_entity_id)
            throw Error(ErrorCode::limit, "Audio asset identity limit exceeded");
        const AudioAssetId id{project.next_asset_id++};
        project.assets.push_back({id, cmd.name, cmd.content->metadata(), cmd.content});
        created_assets.push_back(id);
    }
    LibraryAudio read_library(const std::string& id) {
        if (!media.library) throw Error(ErrorCode::invalid, "This client has no sample library");
        if (++library_sounds > max_library_sounds)
            throw Error(ErrorCode::limit, "One transaction adds at most " + std::to_string(max_library_sounds) + " sounds of the library");
        return media.library(id);
    }
    void operator()(const AddLibrarySound& cmd) {
        auto sound = read_library(cmd.sound);
        (*this)(AdmitAudioAsset{cmd.name.empty() ? std::move(sound.name) : cmd.name, std::move(sound.content)});
    }
    void operator()(const RenameAudioAsset& cmd) { get(project.assets, cmd.asset).name = cmd.name; }
    void operator()(const SetAssetTempo& cmd) { get(project.assets, cmd.asset).tempo = cmd.tempo; }
    void operator()(const ClearAssetTempo& cmd) { get(project.assets, cmd.asset).tempo.reset(); }
    void operator()(const RemoveAudioAsset& cmd) {
        erase(project.assets, cmd.asset);
        for (auto& relation : project.relations)
            if (relation.measured && (relation.measured->from == cmd.asset || relation.measured->to == cmd.asset)) relation.measured.reset();
    }
    void operator()(const ReattachAudioAsset& cmd) {
        const auto& original = get(project.assets, cmd.asset).metadata;
        if (!cmd.content || cmd.content->metadata() != original)
            throw Error(ErrorCode::invalid, "Select a copy of the exact original audio file");
        for (auto& asset : project.assets)
            if (asset.metadata == original) asset.content = cmd.content;
    }
    void operator()(const BindDeviceAudio& cmd) {
        auto& instrument = get(project.tracks, cmd.track).instrument;
        auto candidate = devices.effective(instrument, deferred);
        bind_audio(candidate, devices.audio_binding(candidate, cmd.binding), cmd.asset);
        instrument = devices.effective(candidate, deferred);
        defer(cmd.track);
    }
    void operator()(const BindInsertAudio& cmd) {
        auto& slot = processor_slot(cmd.channel, cmd.slot);
        auto candidate = devices.effective_effect(slot.state, deferred);
        bind_audio(candidate, devices.effect_audio_binding(candidate, cmd.binding), cmd.asset);
        slot.state = devices.effective_effect(candidate, deferred);
        defer(cmd.channel, cmd.slot);
    }
    void bind_audio(DeviceState& state, const AudioBindingDescriptor& descriptor, AudioAssetId id) const {
        auto& bindings = state.audio_bindings;
        const auto position = std::ranges::lower_bound(bindings, descriptor.id, {}, &DeviceAudioBinding::id);
        const bool present = position != bindings.end() && position->id == descriptor.id;
        if (id.value == 0) {
            if (present) bindings.erase(position);
            return;
        }
        const auto* asset = find_asset(project, id);
        if (!asset) throw Error(ErrorCode::missing, "Audio asset does not exist");
        if (asset->metadata.channels > descriptor.max_channels)
            throw Error(ErrorCode::invalid, "Audio asset channel layout is incompatible with the binding");
        if (present) position->asset = id;
        else bindings.insert(position, {std::string(descriptor.id), id});
    }
    void operator()(const RemoveTrack& cmd) {
        erase(project.tracks, cmd.track);
        release_key(cmd.track.value);
        std::erase_if(project.relations, [&](const Relation& relation) { return relation.from == cmd.track || relation.to == cmd.track; });
        std::erase_if(project.parts, [&](const Part& part) { return part.track == cmd.track; });
        std::erase_if(project.sounds, [&](const SoundPart& sound) { return sound.channel == cmd.track.value; });
        drop_unused_variants();
    }
    // A variant goes with the last part or sound that had it.
    void drop_unused_variants() {
        std::set<VariantId> used;
        for (const auto& part : project.parts) {
            used.insert(part.active);
            for (const auto& version : part.versions) used.insert(version.variant);
        }
        for (const auto& sound : project.sounds) {
            used.insert(sound.active);
            for (const auto& version : sound.versions) used.insert(version.variant);
        }
        std::erase_if(project.part_variants, [&](const PartVariant& variant) { return !used.contains(variant.id); });
        std::erase_if(project.kept_audio, [&](const KeptAudio& kept) { return kept.variant.value && !used.contains(kept.variant); });
    }
    // The copy of a pattern for a new variant. Its name says which one it belongs to.
    PatternId pattern_for(PatternId id, VariantId variant) {
        auto name = get(project.patterns, id).name;
        for (const auto& other : project.part_variants)
            if (const auto mark = " (" + other.name + ")"; name.size() > mark.size() && name.ends_with(mark)) {
                name.resize(name.size() - mark.size());
                break;
            }
        const auto longer = name + " (" + get(project.part_variants, variant).name + ")";
        return clone_pattern(id, valid_name(longer) ? &longer : nullptr);
    }
    PartEditor part_editor(VariantId variant) {
        return {project, [this] { return allocate(); }, [this] { return hidden(); }, [this] { return next_source(); },
                [this](MidiSource value) { return add_source(std::move(value)); },
                [this, variant](PatternId id) { return pattern_for(id, variant); }};
    }
    // No track stands for all of them with the pattern row, which is how a section is chosen.
    std::vector<TrackId> check_scope(std::vector<TrackId> tracks, Tick start, Tick& length) {
        if (tracks.size() > max_batch) throw Error(ErrorCode::limit, "Name at most 1024 tracks, or all", {0, {}, "tracks", {}, {}});
        if (std::set(tracks.begin(), tracks.end()).size() != tracks.size())
            throw Error(ErrorCode::invalid, "Duplicate track ID", {0, {}, "tracks", {}, {}});
        if (start.value < 0 || start.value >= max_tick) throw Error(ErrorCode::invalid, "The range starts outside the song", {0, {}, "start", {}, {}});
        if (!length.value) length = {max_tick - start.value};
        if (length.value < 0 || length.value > max_tick - start.value)
            throw Error(ErrorCode::invalid, "The range ends outside the song", {0, {}, "length", {}, {}});
        for (const auto track : tracks)
            if (track != pattern_row) get(project.tracks, track);
        if (tracks.empty()) {
            tracks.push_back(pattern_row);
            for (const auto& track : project.tracks) tracks.push_back(track.id);
        }
        return tracks;
    }
    VariantId add_variant(std::string name, const std::string& otherwise) {
        if (project.part_variants.size() >= max_part_variants) throw Error(ErrorCode::limit, "Too many variants (1,024)");
        const VariantId variant{allocate()};
        for (unsigned number = 2; name.empty(); ++number) {
            auto candidate = otherwise + std::to_string(number);
            if (std::ranges::find(project.part_variants, candidate, &PartVariant::name) == project.part_variants.end()) name = std::move(candidate);
        }
        project.part_variants.push_back({variant, std::move(name)});
        return variant;
    }
    std::vector<std::uint64_t> sound_channels(const std::vector<std::uint64_t>& wanted) {
        const auto all = SoundEditor::channels(project);
        if (wanted.empty()) return all;
        if (std::set(wanted.begin(), wanted.end()).size() != wanted.size())
            throw Error(ErrorCode::invalid, "Duplicate channel ID", {0, {}, "channels", {}, {}});
        for (const auto channel : wanted)
            if (std::ranges::find(all, channel) == all.end())
                throw Error(ErrorCode::missing, "Channel " + std::to_string(channel) + " does not exist", {0, {}, "channels", {}, {}});
        return wanted;
    }
    // Devices that this batch changed become valid before they are kept or replaced.
    void settle_devices() {
        finish();
        trace.devices.clear();
    }
    void operator()(const TrySound& cmd) {
        const auto channels = sound_channels(cmd.channels);
        settle_devices();
        sound_editor().try_variant(channels, add_variant(cmd.name, channels.size() > 1 ? "Mix " : "Sound "));
    }
    void operator()(const SelectSound& cmd) {
        const auto channels = sound_channels(cmd.channels);
        if (cmd.variant.value) get(project.part_variants, cmd.variant);
        settle_devices();
        if (!sound_editor().select_variant(channels, cmd.variant))
            throw Error(ErrorCode::missing, "The sound of these channels does not have that variant", {0, {}, "variant", {}, {}});
        upgrade_effects(project, devices); // The sound may have waited since an older version of an effect.
    }
    void operator()(const SendSoundSettings& cmd) {
        sound_channels({cmd.channel});
        if (cmd.variant.value) get(project.part_variants, cmd.variant);
        settle_devices();
        const auto sound = std::ranges::find(project.sounds, cmd.channel, &SoundPart::channel);
        if (sound != project.sounds.end() && sound->active == cmd.variant)
            throw Error(ErrorCode::invalid, "That variant plays now, so it already has these settings", {0, {}, "variant", {}, {}});
        const auto target = sound == project.sounds.end() ? std::vector<SoundVersion>::iterator{} : std::ranges::find(sound->versions, cmd.variant, &SoundVersion::variant);
        if (sound == project.sounds.end() || target == sound->versions.end())
            throw Error(ErrorCode::missing, "The sound of this channel does not have that variant", {0, {}, "variant", {}, {}});
        auto content = *target->content;
        copy_settings(content, sound_of(project, cmd.channel), cmd.settings, devices);
        target->content = StoredSound(std::move(content));
        // Automation of an instrument that no version has any longer is gone.
        if (const auto track = std::ranges::find(project.tracks, TrackId{cmd.channel}, &Track::id); track != project.tracks.end())
            sound_editor().forget_lanes(*track);
    }
    void operator()(const KeepAudio& cmd) {
        if (cmd.variant.value) get(project.part_variants, cmd.variant);
        get(project.assets, cmd.asset);
        const auto at = std::ranges::lower_bound(project.kept_audio, cmd.variant, {}, &KeptAudio::variant);
        const KeptAudio kept{cmd.variant, cmd.asset, cmd.time};
        if (at != project.kept_audio.end() && at->variant == cmd.variant) *at = kept;
        else project.kept_audio.insert(at, kept);
    }
    void operator()(const ForgetAudio& cmd) {
        if (!std::erase_if(project.kept_audio, [&](const KeptAudio& kept) { return kept.variant == cmd.variant; }))
            throw Error(ErrorCode::missing, "This variant keeps no audio", {0, {}, "variant", {}, {}});
    }
    void operator()(const TryVariant& cmd) {
        auto length = cmd.length;
        const auto tracks = check_scope(cmd.tracks, cmd.start, length);
        const auto variant = add_variant(cmd.name, "Variant ");
        part_editor(variant).try_variant(tracks, cmd.start, {cmd.start.value + length.value}, variant);
    }
    void operator()(const SelectVariant& cmd) {
        auto length = cmd.length;
        const auto tracks = check_scope(cmd.tracks, cmd.start, length);
        if (cmd.variant.value) get(project.part_variants, cmd.variant);
        if (!part_editor(cmd.variant).select_variant(tracks, cmd.start, {cmd.start.value + length.value}, cmd.variant))
            throw Error(ErrorCode::missing, "No part of these tracks in this range has that variant", {0, {}, "variant", {}, {}});
    }
    void operator()(const RenameVariant& cmd) { get(project.part_variants, cmd.variant).name = cmd.name; }
    void operator()(const SetVariantColour& cmd) { get(project.part_variants, cmd.variant).colour = cmd.colour; }
    void operator()(const PutAwayVariant& cmd) { get(project.part_variants, cmd.variant).away = cmd.away; }
    void operator()(const RemoveVariant& cmd) {
        const auto& variant = get(project.part_variants, cmd.variant);
        if (std::ranges::find(project.parts, cmd.variant, &Part::active) != project.parts.end())
            throw Error(ErrorCode::invalid, "Variant \"" + variant.name + "\" is playing. Choose another one there first: variants.select",
                        {0, {}, "variant", {}, {}});
        if (std::ranges::find(project.sounds, cmd.variant, &SoundPart::active) != project.sounds.end())
            throw Error(ErrorCode::invalid, "Variant \"" + variant.name + "\" is playing. Choose another sound there first: variants.select-sound",
                        {0, {}, "variant", {}, {}});
        for (auto& part : project.parts)
            std::erase_if(part.versions, [&](const PartVersion& version) { return version.variant == cmd.variant; });
        // With Original alone there is nothing to choose.
        std::erase_if(project.parts, [](const Part& part) { return part.versions.empty(); });
        for (auto& sound : project.sounds)
            std::erase_if(sound.versions, [&](const SoundVersion& version) { return version.variant == cmd.variant; });
        std::erase_if(project.sounds, [](const SoundPart& sound) { return sound.versions.empty(); });
        for (auto& track : project.tracks) sound_editor().forget_lanes(track);
        drop_unused_variants();
    }
    void operator()(const AddClip& cmd) {
        auto& target = get(project.tracks, cmd.track).clips;
        const ClipId id{allocate()};
        const auto source_id = add_source({{}, cmd.name, cmd.length, {}});
        target.push_back({id, cmd.name, cmd.start, cmd.length, source_id});
    }
    void operator()(const MoveClip& cmd) {
        auto& current = clips(cmd.clip);
        auto& target = get(project.tracks, cmd.track).clips;
        auto& clip = get(current, cmd.clip);
        clip.start = cmd.start;
        if (&current != &target) {
            target.push_back(std::move(clip));
            erase(current, cmd.clip);
        }
    }
    void operator()(const RenameClip& cmd) { get(clips(cmd.clip), cmd.clip).name = cmd.name; }
    void operator()(const ResizeClip& cmd) {
        const auto& clip = placement(cmd.clip);
        if (clip.length == cmd.length) return;
        if (source_uses(project, clip.source) > 1)
            throw Error(ErrorCode::invalid, "Make this placement unique or resize the shared source explicitly");
        (*this)(ResizeSource{clip.source, cmd.length});
    }
    void operator()(const DuplicateClip& cmd) {
        auto copy = placement(cmd.clip);
        copy.id = {allocate()};
        copy.start = cmd.start;
        copy.source = clone_source(copy.source);
        get(project.tracks, cmd.track).clips.push_back(std::move(copy));
    }
    void operator()(const DuplicateLinked& cmd) {
        auto copy = placement(cmd.clip);
        copy.id = {allocate()};
        copy.start = cmd.start;
        get(project.tracks, cmd.track).clips.push_back(std::move(copy));
    }
    void operator()(const MakeUnique& cmd) {
        auto& clip = placement(cmd.clip);
        clip.source = clone_source(clip.source);
    }
    void operator()(const RebindClip& cmd) {
        auto& clip = placement(cmd.clip);
        clip.length = source(cmd.source).length;
        clip.source = cmd.source;
    }
    void operator()(const AddSource& cmd) { add_source({{}, cmd.name, cmd.length, {}}); }
    void operator()(const RenameSource& cmd) { source(cmd.source).name = cmd.name; }
    void operator()(const ResizeSource& cmd) {
        if (source(cmd.source).length != cmd.length)
            for (const auto& pattern : project.patterns)
                if (std::ranges::find(pattern.lanes, cmd.source, &PatternLane::source) != pattern.lanes.end())
                    throw Error(ErrorCode::invalid, "Resize the pattern to change its lane source length");
        source(cmd.source).length = cmd.length;
        fit_controls(source(cmd.source));
        for (auto& track : project.tracks)
            for (auto& clip : track.clips)
                if (clip.source == cmd.source) clip.length = cmd.length;
        for (auto& part : project.parts)
            for (auto& version : part.versions)
                if (!std::ranges::binary_search(version.content.sources, cmd.source, {}, &MidiSource::id))
                    for (auto& clip : version.content.clips)
                        if (clip.source == cmd.source) clip.length = cmd.length;
    }
    void operator()(const DuplicateSource& cmd) { clone_source(cmd.source, &cmd.name); }
    void operator()(const RemoveSource& cmd) {
        source(cmd.source);
        const auto count = source_uses(project, cmd.source);
        if (count != 0) {
            std::string references;
            std::size_t reported = 0;
            for (const auto& track : project.tracks)
                for (const auto& clip : track.clips)
                    if (clip.source == cmd.source && reported++ < 8)
                        references += " " + std::to_string(clip.id.value);
            throw Error(ErrorCode::invalid, "MIDI source has " + std::to_string(count) +
                                            " clip or pattern lane reference(s), with the variants that are not playing. Clip IDs:" + references);
        }
        erase(project.sources, cmd.source);
    }
    void operator()(const RemoveUnusedSources&) {
        std::erase_if(project.sources, [&](const MidiSource& source) { return source_uses(project, source.id) == 0; });
    }
    void operator()(const PlaceSource& cmd) {
        const auto length = source(cmd.source).length;
        get(project.tracks, cmd.track).clips.push_back({{allocate()}, cmd.name, cmd.start, length, cmd.source});
    }
    void operator()(const RemoveClip& cmd) { erase(clips(cmd.clip), cmd.clip); }
    template<class Owner> void operator()(const InsertNote<Owner>& cmd) {
        source(cmd.owner).notes.push_back({{allocate()}, cmd.note});
    }
    [[noreturn]] static void refuse_note(std::size_t index, const char* reason) {
        throw Error(ErrorCode::invalid, "Note at index " + std::to_string(index) + ": " + reason, {0, {}, "notes", {}, {}});
    }
    static void validate_note_list(const MidiSource& clip, const std::vector<NoteData>& list, bool allow_empty) {
        if (!allow_empty && list.empty())
            throw Error(ErrorCode::invalid, "Note list must contain at least one note");
        if (list.size() > max_bulk_notes)
            throw Error(ErrorCode::limit, "Note list exceeds maximum of 8192 notes");
        for (std::size_t i = 0; i < list.size(); ++i) {
            const auto& n = list[i];
            if (n.pitch > 127 || n.velocity == 0 || n.velocity > 127)
                refuse_note(i, "invalid MIDI pitch or velocity");
            if (n.start.value < 0 || n.start.value > max_tick || n.duration.value <= 0 ||
                n.duration.value > max_tick || n.start.value > max_tick - n.duration.value)
                refuse_note(i, "start or duration out of range");
            if (n.start.value + n.duration.value > clip.length.value)
                refuse_note(i, "note does not fit in its MIDI source");
        }
    }
    template<class Owner> void operator()(const InsertNotes<Owner>& cmd) {
        auto& clip = source(cmd.owner);
        validate_note_list(clip, cmd.notes, false);
        clip.notes.reserve(clip.notes.size() + cmd.notes.size());
        for (const auto& data : cmd.notes) clip.notes.push_back({{allocate()}, data});
    }
    template<class Owner> void operator()(const ReplaceNotes<Owner>& cmd) {
        auto& clip = source(cmd.owner);
        validate_note_list(clip, cmd.notes, true);
        clip.notes.clear();
        clip.notes.reserve(cmd.notes.size());
        for (const auto& data : cmd.notes) clip.notes.push_back({{allocate()}, data});
    }
    template<class Owner> void operator()(const ShiftNotes<Owner>& cmd) {
        auto& clip = source(cmd.owner);
        if (cmd.offset.value < -max_tick || cmd.offset.value > max_tick ||
            cmd.semitones < -127 || cmd.semitones > 127)
            throw Error(ErrorCode::invalid, "Note movement is out of range");
        for (auto index : note_indices(clip, cmd.notes)) {
            auto& data = clip.notes[index].data;
            if (data.pitch > 127) throw Error(ErrorCode::invalid, "Move requires a valid starting pitch");
            const auto pitch = static_cast<int>(data.pitch) + cmd.semitones;
            if (pitch < 0 || pitch > 127) throw Error(ErrorCode::invalid, "Move would exceed MIDI pitch range");
            data.pitch = static_cast<unsigned>(pitch);
            if (data.start.value < 0 || data.start.value > max_tick)
                throw Error(ErrorCode::invalid, "Move requires a valid starting tick");
            data.start.value += cmd.offset.value;
        }
    }

    template<class Owner> void operator()(const SnapNotes<Owner>& cmd) {
        auto& clip = source(cmd.owner);
        const auto step = cmd.step.value;
        if (step <= 0 || step > max_tick) throw Error(ErrorCode::invalid, "Invalid quantization grid");
        for (auto index : note_indices(clip, cmd.notes)) {
            auto& data = clip.notes[index].data;
            if (data.duration.value <= 0 || data.duration.value > clip.length.value ||
                data.start.value < 0 || data.start.value > clip.length.value - data.duration.value)
                throw Error(ErrorCode::invalid, "Quantize requires notes that fit in the clip");
            const auto nearest = (data.start.value + step / 2) / step;
            const auto last = (clip.length.value - data.duration.value) / step;
            data.start.value = std::min(nearest, last) * step;
        }
    }

    template<class Owner> void operator()(const CopyNotes<Owner>& cmd) {
        auto& clip = source(cmd.owner);
        const auto indices = note_indices(clip, cmd.notes);
        auto first = clip.length.value;
        std::int64_t last = 0;
        for (auto index : indices) {
            const auto& data = clip.notes[index].data;
            if (data.duration.value <= 0 || data.duration.value > clip.length.value ||
                data.start.value < 0 || data.start.value > clip.length.value - data.duration.value)
                throw Error(ErrorCode::invalid, "Duplicate requires notes that fit in the clip");
            first = std::min(first, data.start.value);
            last = std::max(last, data.start.value + data.duration.value);
        }
        for (auto index : indices) {
            auto data = clip.notes[index].data;
            data.start.value += last - first;
            if (data.start.value > clip.length.value - data.duration.value)
                throw Error(ErrorCode::invalid, "Duplicated notes would not fit in the clip");
            clip.notes.push_back({{allocate()}, data});
        }
    }

    void operator()(const EditNote& cmd) { get(notes(project, cmd.note), cmd.note).data = cmd.replacement; }
    void operator()(const RemoveNote& cmd) { erase(notes(project, cmd.note), cmd.note); }
};

// Approximate heap use of one snapshot. Audio content and opaque device state are shared.
std::size_t estimated_bytes(const Project& project) {
    const auto lanes = [](const std::vector<Automation>& list) {
        std::size_t total = list.size() * sizeof(Automation);
        for (const auto& lane : list) total += lane.points.size() * sizeof(AutomationPoint);
        return total;
    };
    const auto chain = [](const std::vector<Insert>& list) {
        std::size_t total = list.size() * sizeof(Insert);
        for (const auto& insert : list) total += insert.state.parameters.size() * sizeof(DeviceParameter);
        return total;
    };
    const auto sources = [](const std::vector<MidiSource>& list) {
        std::size_t total = 0;
        for (const auto& source : list) {
            total += sizeof(MidiSource) + source.notes.size() * sizeof(Note);
            for (const auto& lane : source.controls) total += sizeof(ControlLane) + lane.points.size() * sizeof(AutomationPoint);
        }
        return total;
    };
    const auto regions = [](const std::vector<AudioRegion>& list) {
        std::size_t total = list.size() * sizeof(AudioRegion);
        for (const auto& region : list) total += region.takes.size() * sizeof(AudioTake);
        return total;
    };
    std::size_t bytes = sizeof(Project) + sources(project.sources) + project.part_variants.size() * sizeof(PartVariant) + lanes(project.master_automation) + chain(project.master_inserts) +
        project.assets.size() * sizeof(AudioAsset) + project.pattern_placements.size() * sizeof(PatternPlacement) +
        project.markers.size() * sizeof(Marker) + project.relations.size() * sizeof(Relation) + project.kept_audio.size() * sizeof(KeptAudio);
    for (const auto& script : project.scripts) bytes += sizeof(SavedScript) + script.source.size() + script.arguments.size();
    for (const auto& part : project.parts) {
        bytes += sizeof(Part);
        for (const auto& [variant, content] : part.versions)
            bytes += sizeof(PartVersion) + sources(content.sources) + content.clips.size() * sizeof(MidiClip) + regions(content.regions) + lanes(content.automation) +
                content.placements.size() * sizeof(PatternPlacement);
    }
    // Every step shares the content of the sounds that wait.
    for (const auto& sound : project.sounds) bytes += sizeof(SoundPart) + sound.versions.size() * sizeof(SoundVersion);
    for (const auto& pattern : project.patterns) bytes += sizeof(Pattern) + pattern.lanes.size() * sizeof(PatternLane);
    for (const auto& group : project.groups) bytes += sizeof(Group) + lanes(group.automation) + chain(group.inserts);
    for (const auto& track : project.tracks) {
        bytes += sizeof(Track) + track.clips.size() * sizeof(MidiClip) + regions(track.regions) +
            track.instrument.parameters.size() * sizeof(DeviceParameter) + lanes(track.automation) + lanes(track.asleep) + chain(track.inserts);
    }
    return bytes;
}

} // namespace

bool upgrade_effects(std::vector<Insert>& inserts, std::vector<Automation>& automation, const DeviceCatalog& devices) {
    bool changed = false;
    for (auto& insert : inserts) {
        const auto* provider = insert.state.type.empty() ? nullptr : devices.processor_effect(insert.state.type);
        if (!provider || provider->schema == insert.state.schema || !provider->migrate) continue;
        DeviceState next;
        try { next = devices.effective_effect(insert.state); }
        catch (const Error&) { continue; } // Stays as stored and reports its error where it is used.
        for (auto& lane : automation)
            if (lane.slot == insert.id) {
                for (auto& point : lane.points)
                    point.value = devices.effective_automation(insert.state, lane.parameter, point.value);
                lane.parameter = devices.effective_parameter(insert.state, lane.parameter);
            }
        if (!insert.tags.empty()) carry_tags(insert.tags, settings_mark(insert.state), settings_mark(next));
        insert.state = std::move(next);
        changed = true;
    }
    return changed;
}

bool upgrade_effects(Project& project, const DeviceCatalog& devices) {
    bool changed = upgrade_effects(project.master_inserts, project.master_automation, devices);
    for (auto& track : project.tracks) changed |= upgrade_effects(track.inserts, track.automation, devices);
    for (auto& group : project.groups) changed |= upgrade_effects(group.inserts, group.automation, devices);
    return changed;
}

Session::Session(Project project, const DeviceCatalog& devices, const MediaServices& media)
    : devices_(devices), media_(media) {
    validate(project);
    // Check installed kernels before replacing the current session. Missing slots remain editable.
    const auto check_chain = [&](const std::vector<Insert>& slots) {
        for (const auto& slot : slots)
            if (const auto* effect = devices_.effect(slot.type); effect && !slot.bypass)
                effect->checked_kernel(slot.value);
    };
    for (const auto& track : project.tracks) check_chain(track.inserts);
    for (const auto& group : project.groups) check_chain(group.inserts);
    check_chain(project.master_inserts);
    upgrade_effects(project, devices_);
    state_ = {0, std::make_shared<const Project>(std::move(project))};
}

Snapshot Session::snapshot() const {
    const std::scoped_lock lock(mutex_);
    return state_;
}

bool Session::can_undo() const {
    const std::scoped_lock lock(mutex_);
    return !undo_.empty();
}

bool Session::can_redo() const {
    const std::scoped_lock lock(mutex_);
    return !redo_.empty();
}

void Session::check_base(Revision base) const {
    if (base != state_.revision) throw Error(ErrorCode::conflict, "Working revision changed");
    if (base == std::numeric_limits<Revision>::max()) throw Error(ErrorCode::limit, "Revision space exhausted");
}

namespace {
// One transaction in progress. Session and Candidate share it, so both leave the same project.
struct Draft {
    Draft(const Project& base, const DeviceCatalog& devices, const MediaServices& media, std::size_t creation_limit)
        : project(std::make_shared<Project>(base)),
          apply{*project, devices, media, created, created_sources, created_timing, created_assets, creation_limit} {
        upgrade_effects(*project, devices);
    }
    Draft(const Draft&) = delete;
    Draft& operator=(const Draft&) = delete;

    static bool sorted(const Project& project) {
        return std::ranges::is_sorted(project.tempos, {}, &TempoPoint::start) && std::ranges::is_sorted(project.meters, {}, &MeterPoint::start) &&
               std::ranges::is_sorted(project.markers, {}, marker_order);
    }
    static std::pair<Tick, MarkerId> marker_order(const Marker& marker) { return {marker.start, marker.id}; }
    // Applies the command at this position of the batch.
    void run(std::size_t index, const Command& command) {
        apply.trace.command = index;
        std::visit(apply, command);
    }
    // Throws, with the command that caused it, for a settled project that breaks a rule because of an earlier command.
    static void check_causes(const Project& project, const Trace& trace) {
        if (const auto off = meters_off_bar(project.meters); !off.empty())
            if (const auto cause = trace.meters.find(off.front().point.id.value); cause != trace.meters.end())
                throw Error(ErrorCode::invalid, describe_off_bar(off), {cause->second.command, {}, cause->second.field, {}, {}});
        for (const auto& group : trace.groups)
            if (const auto users = describe_users(project, group.id); !users.empty())
                throw Error(ErrorCode::invalid, "Group " + std::to_string(group.id.value) + " \"" + group.name + "\" is still in use by " + users +
                            ". Send them elsewhere first: routing.output, routing.set-send-destination or routing.remove-send",
                            {group.command, {}, "group", {}, {}});
    }
    static std::string join(const std::vector<std::string>& items) {
        constexpr std::size_t listed = 8;
        std::string text;
        for (std::size_t i = 0; i < std::min(items.size(), listed); ++i) text += (i ? ", " : "") + items[i];
        if (items.size() > listed) text += " and " + std::to_string(items.size() - listed) + " more";
        return text;
    }
    static std::string describe_off_bar(const std::vector<MeterOffBar>& off) {
        std::vector<std::string> points;
        for (const auto& [point, before, after] : off)
            points.push_back("point " + std::to_string(point.id.value) + " at tick " + std::to_string(point.start.value) +
                             " (bar lines at " + std::to_string(before.value) + " and " + std::to_string(after.value) + ")");
        return "This change leaves meter points off a bar line: " + join(points) + ". Move or remove them in the same batch";
    }
    static std::string describe_users(const Project& project, GroupId group) {
        std::vector<std::string> users;
        for (const auto& track : project.tracks) {
            const auto name = "track " + std::to_string(track.id.value) + " \"" + track.name + "\"";
            if (track.output == group) users.push_back(name + " (output)");
            if (find_send(track, group)) users.push_back(name + " (send)");
        }
        return join(users);
    }
    // The state after a batch: device rules applied once and timing in order.
    static void settle(Apply& apply, bool reading = false) {
        apply.finish(reading);
        std::ranges::sort(apply.project.tempos, {}, &TempoPoint::start);
        std::ranges::sort(apply.project.meters, {}, &MeterPoint::start);
        std::ranges::sort(apply.project.markers, {}, marker_order);
    }
    bool settled() const { return apply.trace.devices.empty() && sorted(*project); }
    // A settled copy. The draft goes on unsettled, as it would inside a batch.
    std::shared_ptr<Project> settled_copy(bool reading = false) const {
        auto copy = std::make_shared<Project>(*project);
        auto ids = created;
        auto sources = created_sources;
        auto timing = created_timing;
        auto assets = created_assets;
        Apply last{*copy, apply.devices, apply.media, ids, sources, timing, assets, apply.creation_limit, apply.trace};
        settle(last, reading);
        return copy;
    }

    std::shared_ptr<Project> project;
    std::vector<std::uint64_t> created;
    std::vector<SourceId> created_sources;
    std::vector<std::uint64_t> created_timing;
    std::vector<AudioAssetId> created_assets;
    Apply apply;
};

// Validates a settled project and compares it with its base.
EditResult conclude(const Snapshot& base, std::shared_ptr<Project> candidate, std::vector<std::uint64_t> created,
                    std::vector<SourceId> sources, std::vector<std::uint64_t> timing, std::vector<AudioAssetId> assets,
                    std::vector<std::string> missing_sounds = {}, std::vector<AlignTrackPhaseReport> alignments = {}) {
    validate(*candidate);
    const bool solo_changed = std::ranges::any_of(candidate->tracks, [&](const Track& track) {
        const auto before = std::ranges::find(base.project->tracks, track.id, &Track::id);
        return track.mix.solo != (before != base.project->tracks.end() && before->mix.solo);
    });
    if (same_music(*candidate, *base.project) && std::ranges::equal(candidate->assets, base.project->assets,
        {}, &AudioAsset::content, &AudioAsset::content)) {
        if (!solo_changed) return {base, {}, {}, {}, {}, {}, std::move(missing_sounds), std::move(alignments)};
        // Only what the musician listens to changed: the music is still this revision.
        return {{base.revision, std::move(candidate)}, {}, {}, {}, {}, true, std::move(missing_sounds), std::move(alignments)};
    }
    return {{base.revision + 1, std::move(candidate)}, std::move(created), std::move(sources), std::move(timing), std::move(assets), solo_changed,
            std::move(missing_sounds), std::move(alignments)};
}
} // namespace

struct Candidate::Draft : kj::Draft {
    using kj::Draft::Draft;
};

Candidate::Candidate(Snapshot base, const DeviceCatalog& devices, const MediaServices& media, BatchLimits limits)
    : base_(std::move(base)), devices_(&devices), media_(&media), limits_(limits) {
    restart();
}
Candidate::~Candidate() = default;
Candidate::Candidate(Candidate&&) noexcept = default;
Candidate& Candidate::operator=(Candidate&&) noexcept = default;

void Candidate::restart() {
    draft_ = std::make_unique<Draft>(*base_.project, *devices_, *media_, limits_.created);
    for (std::size_t i = 0; i < commands_.size(); ++i) draft_->run(i, commands_[i]);
    settled_.reset();
}

Candidate::Created Candidate::apply(Command command) {
    if (commands_.size() >= limits_.commands) throw Error(ErrorCode::limit, "Too many operations in one transaction");
    auto& draft = *draft_;
    const auto entities = draft.created.size(), sources = draft.created_sources.size(), timing = draft.created_timing.size(),
               assets = draft.created_assets.size(),
               missing = draft.apply.missing_sounds.size();
    commands_.push_back(std::move(command));
    try {
        draft.run(commands_.size() - 1, commands_.back());
    } catch (...) {
        commands_.pop_back();
        restart(); // The command can have changed part of the draft.
        throw;
    }
    settled_.reset();
    const auto added = [](const auto& all, std::size_t from) {
        std::vector<std::uint64_t> ids;
        for (auto i = from; i < all.size(); ++i) {
            if constexpr (requires { all[i].value; }) ids.push_back(all[i].value);
            else ids.push_back(all[i]);
        }
        return ids;
    };
    return {added(draft.created, entities), added(draft.created_sources, sources), added(draft.created_timing, timing),
            added(draft.created_assets, assets),
            {draft.apply.missing_sounds.begin() + static_cast<std::ptrdiff_t>(missing), draft.apply.missing_sounds.end()}};
}

const Project& Candidate::project() {
    if (draft_->settled()) return *draft_->project;
    if (!settled_) settled_ = draft_->settled_copy(true);
    return *settled_;
}

void Candidate::check() const {
    const auto settled = draft_->settled_copy();
    Draft::check_causes(*settled, draft_->apply.trace);
    validate(*settled);
}

EditResult Candidate::result() const {
    if (commands_.empty()) return {base_, {}};
    auto settled = draft_->settled_copy();
    Draft::check_causes(*settled, draft_->apply.trace);
    return conclude(base_, std::move(settled), draft_->created, draft_->created_sources, draft_->created_timing, draft_->created_assets,
                    draft_->apply.missing_sounds, draft_->apply.alignments);
}

EditResult Session::prepare(std::span<const Command> commands, BatchLimits limits) const {
    if (commands.empty() || commands.size() > limits.commands) throw Error(ErrorCode::limit, "Invalid batch size");
    Draft draft(*state_.project, devices_, media_, limits.created);
    for (std::size_t i = 0; i < commands.size(); ++i) {
        try {
            draft.run(i, commands[i]);
        } catch (const Error& error) {
            auto where = error.fault.value_or(CommandFault{});
            where.index = i;
            throw Error(error.code, error.what(), std::move(where));
        }
    }
    Draft::settle(draft.apply);
    Draft::check_causes(*draft.project, draft.apply.trace);
    return conclude(state_, std::move(draft.project), std::move(draft.created), std::move(draft.created_sources),
                    std::move(draft.created_timing), std::move(draft.created_assets), std::move(draft.apply.missing_sounds),
                    std::move(draft.apply.alignments));
}

EditResult Session::preview(Revision base, std::span<const Command> commands, BatchLimits limits) const {
    const std::scoped_lock lock(mutex_);
    check_base(base);
    return prepare(commands, limits);
}

EditResult Session::commit(Revision base, std::span<const Command> commands, BatchLimits limits) {
    const std::scoped_lock lock(mutex_);
    check_base(base);
    auto result = prepare(commands, limits);
    if (result.state.revision == state_.revision) {
        state_ = result.state; // At most Solo differs.
        return result;
    }
    remember(undo_, state_.project);
    redo_.clear();
    advance(result.state);
    return result;
}

void Session::advance(const Snapshot& next) {
    remember(past_, state_.project);
    if (past_.size() > past_capacity) past_.pop_front();
    state_ = next;
}

std::shared_ptr<const Project> Session::past(Revision revision) const {
    const std::scoped_lock lock(mutex_);
    if (revision == state_.revision) return state_.project;
    if (revision > state_.revision || state_.revision - revision > past_.size()) return nullptr;
    return past_[past_.size() - static_cast<std::size_t>(state_.revision - revision)].project;
}

void Session::remember(Steps& steps, std::shared_ptr<const Project> project, std::string name, std::optional<MusicOrigin> origin) {
    const auto bytes = estimated_bytes(*project);
    steps.push_back({std::move(project), std::move(name), bytes, std::move(origin)});
    std::size_t total = 0;
    for (const auto& entry : steps) total += entry.bytes;
    while (steps.size() > history_capacity || (steps.size() > history_floor && total > history_budget_bytes)) {
        total -= steps.front().bytes;
        steps.pop_front();
    }
}

EditResult Session::commit(Revision base, std::span<const Command> commands, BatchLimits limits,
                           const HistoryStep& step) {
    if (!step.owner || step.name.size() > max_step_name_bytes || !valid_name(step.name))
        throw Error(ErrorCode::invalid, "A step name needs 1 to 64 UTF-8 bytes without control characters");
    const std::scoped_lock lock(mutex_);
    check_base(base);
    auto result = prepare(commands, limits);
    if (result.state.revision == state_.revision) {
        state_ = result.state; // At most Solo differs.
        return result;
    }
    const bool open = open_owner_ == step.owner && open_revision_ == state_.revision &&
                      !undo_.empty() && undo_.back().name == step.name;
    if (!open) remember(undo_, state_.project, step.name);
    redo_.clear();
    advance(result.state);
    open_owner_ = step.owner;
    open_revision_ = state_.revision;
    return result;
}

std::string Session::step_name(bool redo) const {
    const std::scoped_lock lock(mutex_);
    const auto& steps = redo ? redo_ : undo_;
    return steps.empty() ? std::string{} : steps.back().name;
}

EditResult Session::amend(Revision base, std::span<const Command> commands, BatchLimits limits) {
    const std::scoped_lock lock(mutex_);
    check_base(base);
    auto result = prepare(commands, limits);
    if (result.state.revision == state_.revision) {
        state_ = result.state; // At most Solo differs.
        return result;
    }
    if (undo_.empty()) remember(undo_, state_.project);
    redo_.clear();
    advance(result.state);
    return result;
}

EditResult Session::replace(Revision base, Project music, const MusicOrigin& here, const std::string& name) {
    if (name.size() > max_step_name_bytes || !valid_name(name)) throw Error(ErrorCode::invalid, "A step name needs 1 to 64 UTF-8 bytes without control characters");
    const std::scoped_lock lock(mutex_);
    check_base(base);
    const auto& current = *state_.project;
    carry_solo(music, current); // Solo belongs to who is listening, not to the version.
    music.next_id = std::max(music.next_id, current.next_id);
    music.next_source_id = std::max(music.next_source_id, current.next_source_id);
    music.next_timing_id = std::max(music.next_timing_id, current.next_timing_id);
    music.next_asset_id = std::max(music.next_asset_id, current.next_asset_id);
    // Recordings that both hold stay in memory once.
    for (auto& asset : music.assets)
        for (const auto& held : current.assets)
            if (held.content && held.metadata == asset.metadata) { asset.content = held.content; break; }
    upgrade_effects(music, devices_);
    auto result = conclude(state_, std::make_shared<Project>(std::move(music)), {}, {}, {}, {});
    // The step is kept even when the music is equal, because it also changes the variant.
    result.state.revision = state_.revision + 1;
    remember(undo_, state_.project, name, here);
    redo_.clear();
    advance(result.state);
    return result;
}

std::optional<MusicOrigin> Session::step_origin(bool redo) const {
    const std::scoped_lock lock(mutex_);
    const auto& steps = redo ? redo_ : undo_;
    return steps.empty() ? std::nullopt : steps.back().origin;
}

void Session::rename_origin(const std::string& variant, const std::string& to) {
    const std::scoped_lock lock(mutex_);
    for (auto* steps : {&undo_, &redo_})
        for (auto& entry : *steps)
            if (entry.origin && entry.origin->variant == variant) entry.origin->variant = to;
}

void Session::forget_origins() {
    const std::scoped_lock lock(mutex_);
    for (auto* steps : {&undo_, &redo_})
        for (auto& entry : *steps) entry.origin.reset();
}

Snapshot Session::restore(Revision base, Steps& source, Steps& destination, const MusicOrigin& here) {
    check_base(base);
    if (source.empty()) throw Error(ErrorCode::history, "No history entry available");
    auto candidate = std::make_shared<Project>(*source.back().project);
    carry_solo(*candidate, *state_.project);
    candidate->next_id = state_.project->next_id;
    candidate->next_source_id = state_.project->next_source_id;
    candidate->next_timing_id = state_.project->next_timing_id;
    candidate->next_asset_id = state_.project->next_asset_id;
    upgrade_effects(*candidate, devices_);
    remember(destination, state_.project, source.back().name, source.back().origin ? std::optional(here) : std::nullopt);
    source.pop_back();
    advance({state_.revision + 1, std::move(candidate)});
    return state_;
}

SessionHistory Session::history() const {
    const std::scoped_lock lock(mutex_);
    SessionHistory result;
    const auto keep = [](const Steps& steps, std::vector<std::shared_ptr<const Project>>& kept) {
        for (const auto& entry : steps) {
            if (entry.origin) kept.clear(); // The step itself and those behind it.
            else kept.push_back(entry.project);
        }
    };
    keep(undo_, result.undo);
    keep(redo_, result.redo);
    return result;
}

void Session::restore_history(const SessionHistory& history) {
    for (const auto* list : {&history.undo, &history.redo})
        for (const auto& entry : *list) {
            if (!entry) throw Error(ErrorCode::invalid, "Missing history entry");
            validate(*entry);
        }
    const std::scoped_lock lock(mutex_);
    undo_.clear();
    redo_.clear();
    for (const auto& entry : history.undo) remember(undo_, entry);
    for (const auto& entry : history.redo) remember(redo_, entry);
}

Snapshot Session::undo(Revision base, const MusicOrigin& here) {
    const std::scoped_lock lock(mutex_);
    return restore(base, undo_, redo_, here);
}

Snapshot Session::redo(Revision base, const MusicOrigin& here) {
    const std::scoped_lock lock(mutex_);
    return restore(base, redo_, undo_, here);
}

std::shared_ptr<const Project> heard_project(std::shared_ptr<const Project> project, std::span<const Command> commands) {
    if (!any_solo(*project)) return project;
    auto result = without_solo(*project);
    for (const auto& command : commands)
        if (const auto* solo = std::get_if<SetTrackSolo>(&command))
            if (const auto track = std::ranges::find(result.tracks, solo->track, &Track::id); track != result.tracks.end())
                track->mix.solo = solo->solo;
    return std::make_shared<const Project>(std::move(result));
}

} // namespace kj
