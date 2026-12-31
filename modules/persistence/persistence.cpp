#include "device_records.hpp"

#include <kj/persistence.hpp>

#include <kj/records.hpp>
#include <kj/legacy_instruments.hpp>

#include <fstream>
#include <iomanip>
#include <utility>

namespace kj {
#ifdef KJ_PERSISTENCE_TEST
void storage_checkpoint(std::string_view);
#endif
namespace {

bool flag(Record& record) {
    const auto value = record.integer<unsigned>();
    if (value > 1) throw Error(ErrorCode::format, "Expected a binary mixer flag");
    return value == 1;
}

AutomationPoint curve_point(Record& record, unsigned format) {
    AutomationPoint point{{record.integer<std::int64_t>()}, record.integer<int>()};
    if (format >= 19 && record.more()) {
        // Format 19 adds the segment curve. Straight segments keep two fields.
        point.curve = record.integer<int>();
        if (!point.curve) throw Error(ErrorCode::format, "Invalid automation curve");
    }
    return point;
}

} // namespace

namespace {

Project read_records(std::istream& stream, unsigned format) {
    auto metadata = next(stream);
    if (metadata.word() != "project") throw Error(ErrorCode::format, "Expected project metadata");
    Project project;
    project.name = metadata.name();
    if (format < 3) project.tempos.front().milli_bpm = metadata.integer<unsigned>();
    project.next_id = metadata.integer<std::uint64_t>();
    if (format >= 2) project.next_source_id = metadata.integer<std::uint64_t>();
    if (format >= 3) {
        project.next_timing_id = metadata.integer<std::uint64_t>();
        project.tempos.clear();
        project.meters.clear();
    }
    if (format >= 4) project.master_gain = metadata.integer<int>();
    metadata.end();
    if (format >= 6) {
        auto manifest = next(stream);
        if (manifest.word() != "assets") throw Error(ErrorCode::format, "Expected an asset manifest");
        if (manifest.integer<unsigned>() != 1) throw Error(ErrorCode::version, "Unsupported asset manifest");
        project.next_asset_id = manifest.integer<std::uint64_t>();
        const auto count = manifest.integer<std::size_t>();
        manifest.end();
        if (count > max_audio_assets) throw Error(ErrorCode::limit, "Too many audio assets");
        project.assets.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto asset = next(stream);
            if (asset.word() != "audio-asset") throw Error(ErrorCode::format, "Expected an audio asset");
            project.assets.push_back({
                {asset.integer<std::uint64_t>()}, asset.name(),
                {asset.word(), asset.word(), asset.integer<std::uint64_t>(), asset.integer<unsigned>(),
                 asset.integer<unsigned>(), asset.integer<std::uint64_t>()},
            });
            // Format 23 appends the confirmed tempo, if any.
            if (format >= 23 && asset.more())
                project.assets.back().tempo = AssetTempo{asset.integer<unsigned>(), asset.integer<std::uint64_t>(), asset.integer<unsigned>()};
            asset.end();
        }
    }

    Track* track = nullptr;
    Group* group = nullptr;
    bool routed = false, arranged = false, master = false;
    MidiSource* source = nullptr;
    Pattern* pattern = nullptr;
    bool pattern_section = false;
    Automation* lane = nullptr;
    ControlLane* control = nullptr;
    DeviceState* bound = nullptr; // The effect that insert-audio records belong to.
    DeviceTags* tagged = nullptr; // Of the insert that the last records describe.
    // Format 36: the versions of parts that wait. The records of one are read as a track and then taken from it.
    PartVersion* version = nullptr;
    Track waiting;
    bool in_parts = false;
    // Format 37: the same for the versions of sounds. What equals the channel or an earlier version is named, not written.
    struct { SoundPart* part{}; VariantId variant{}; bool open{}, mixer{}, instrument{}; } sound;
    SoundContent playing;
    std::size_t sound_bytes{}, sound_records{};
    const auto equal_sound = [&](std::uint64_t variant) -> const SoundContent& {
        if (variant == sound.part->active.value) return playing;
        const auto found = std::ranges::find(sound.part->versions, VariantId{variant}, &SoundVersion::variant);
        if (found == sound.part->versions.end()) throw Error(ErrorCode::format, "A sound names a version that does not come before it");
        return *found->content;
    };
    const auto close_version = [&] {
        if (sound.open) {
            if (!sound.mixer) throw Error(ErrorCode::format, "A sound has no mixer settings");
            sound.part->versions.push_back({sound.variant, StoredSound({std::move(waiting.instrument), std::move(waiting.instrument_tags),
                waiting.mix.gain, waiting.mix.pan, waiting.mix.inverted, waiting.output, std::move(waiting.sends), std::move(waiting.inserts),
                waiting.effects_bypass, std::move(waiting.automation)})});
            // A version that only names what others have is short in the file, but not in memory.
            sound_records += sound.part->versions.back().content.facts().records;
            if (sound_records > max_waiting_sound_records) throw Error(ErrorCode::limit, "The sounds that are not playing are too large");
            waiting = {};
            sound = {sound.part, {}, false, false, false};
            track = nullptr;
            lane = nullptr;
        }
        if (!version) return;
        auto& content = version->content;
        content.clips = std::exchange(waiting.clips, {});
        content.regions = std::exchange(waiting.regions, {});
        content.automation = std::exchange(waiting.automation, {});
        version = nullptr;
        track = nullptr;
        source = nullptr;
        control = nullptr;
        lane = nullptr;
    };
    std::size_t device_bytes{};
    const auto record_limit = (format == 1 ? max_entities : (format >= 10 ? 5 : format >= 9 ? 4 : format >= 8 ? 3 : 2) * max_entities + 2 * max_timing_points) +
        (format >= 11 ? max_automation_lanes + max_automation_points : 0) + (format >= 22 ? 2 * max_control_points : 0) +
        (format >= 36 ? 2 * max_waiting_entities + max_part_variants * (max_part_versions + 1) : 0) +
        (format >= 37 ? max_waiting_sound_records : 0) + (format >= 39 ? max_part_variants + 1 : 0);
    for (std::size_t count = 0;; ++count) {
        auto record = next(stream);
        const auto kind = record.word();
        const auto read_binding = [&](DeviceState& device) {
            if (device.audio_bindings.size() == device_max_audio_bindings)
                throw Error(ErrorCode::limit, "Too many audio bindings on one device");
            auto id = record.word();
            auto& total = sound.open ? sound_bytes : device_bytes;
            total += id.size() + device_parameter_weight;
            if (total > (sound.open ? max_waiting_sound_bytes : max_project_device_bytes))
                throw Error(ErrorCode::limit, "Project device state exceeds its limit");
            device.audio_bindings.push_back({std::move(id), {record.integer<std::uint64_t>()}});
        };
        const auto read_tag = [&](DeviceTag& tag) {
            if (!tag.text.empty()) throw Error(ErrorCode::format, "A device has one label and one preset name");
            tag = {record.name(), {record.integer<std::uint64_t>(), record.integer<std::uint64_t>()}};
            if (tag.text.empty()) throw Error(ErrorCode::format, "Expected a device label or preset name");
        };
        if (kind != "insert-audio") bound = nullptr;
        if (kind != "insert-audio" && kind != "insert-label" && kind != "insert-preset") tagged = nullptr;
        if (kind == "end") {
            record.end();
            close_version();
            std::string trailing;
            if (read_record(stream, trailing)) throw Error(ErrorCode::format, "Data after project end");
            break;
        }
        if (count == record_limit) throw Error(ErrorCode::limit, "Too many project records");
        if (version && !track && (kind == "clip" || kind == "region" || kind == "automation" || kind == "asleep")) {
            // The sources of a version come first. What plays them reads like the records of a track.
            track = &waiting;
            source = nullptr;
            control = nullptr;
        }
        if (format >= 36 && kind == "part-variant" && project.parts.empty()) {
            // Format 36 ends with the variants of parts, the parts and the versions that do not sound.
            in_parts = true;
            pattern_section = master = false;
            pattern = nullptr;
            track = nullptr;
            group = nullptr;
            source = nullptr;
            control = nullptr;
            lane = nullptr;
            if (project.part_variants.size() == max_part_variants) throw Error(ErrorCode::limit, "Too many variants (1,024)");
            project.part_variants.push_back({{record.integer<std::uint64_t>()}, record.name(), record.integer<std::uint32_t>(), flag(record)});
        } else if (format >= 37 && in_parts && kind == "sound") {
            // Format 37 follows the parts with the sounds of channels and their versions that do not sound.
            close_version();
            const PartId id{record.integer<std::uint64_t>()};
            const auto channel = record.integer<std::uint64_t>();
            project.sounds.push_back({id, channel, {record.integer<std::uint64_t>()}, {}});
            if (project.sounds.size() > max_entities) throw Error(ErrorCode::limit, "Too many sounds");
            sound = {&project.sounds.back(), {}, false, false, false};
            playing = sound_of(project, channel);
        } else if (format >= 39 && kind == "kept-audio" && !source && (!track || version || sound.open)) {
            // Format 39 ends with the renders that variants keep.
            close_version();
            sound = {};
            if (project.kept_audio.size() > max_part_variants) throw Error(ErrorCode::limit, "Too much kept audio");
            project.kept_audio.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()}, record.integer<std::uint64_t>()});
        } else if (sound.part && kind == "sound-version") {
            close_version();
            if (sound.part->versions.size() == max_part_versions) throw Error(ErrorCode::limit, "A part has at most 32 versions");
            sound.variant = {record.integer<std::uint64_t>()};
            sound.open = true;
            track = &waiting;
        } else if (sound.open && kind == "sound-mixer" && !sound.mixer) {
            sound.mixer = true;
            waiting.mix.gain = record.integer<int>();
            waiting.mix.pan = record.integer<int>();
            waiting.mix.inverted = flag(record);
            waiting.output = {record.integer<std::uint64_t>()};
        } else if (sound.open && kind == "sound-instrument" && !sound.instrument) {
            sound.instrument = true;
            waiting.instrument = read_device(record, stream, sound_bytes, max_waiting_sound_bytes);
        } else if (sound.open && kind == "same-instrument" && !sound.instrument) {
            sound.instrument = true;
            const auto& same = equal_sound(record.integer<std::uint64_t>());
            waiting.instrument = same.instrument;
            waiting.instrument_tags = same.instrument_tags;
        } else if (sound.open && kind == "same-insert") {
            if (waiting.inserts.size() >= max_chain) throw Error(ErrorCode::limit, "Too many inserts");
            const SlotId id{record.integer<std::uint64_t>()};
            const auto& same = equal_sound(record.integer<std::uint64_t>());
            const auto found = std::ranges::find(same.inserts, id, &Insert::id);
            if (found == same.inserts.end()) throw Error(ErrorCode::format, "A sound names an effect that the other version does not have");
            waiting.inserts.push_back(*found);
        } else if (sound.open && kind == "same-automation") {
            if (waiting.automation.size() >= max_automation_lanes) throw Error(ErrorCode::limit, "Too much automation");
            const SlotId id{record.integer<std::uint64_t>()};
            const auto parameter = record.name();
            const auto& same = equal_sound(record.integer<std::uint64_t>());
            const auto found = std::ranges::find_if(same.automation, [&](const Automation& item) { return item.slot == id && item.parameter == parameter; });
            if (found == same.automation.end()) throw Error(ErrorCode::format, "A sound names a lane that the other version does not have");
            waiting.automation.push_back(*found);
            lane = nullptr;
        } else if (in_parts && !sound.part && kind == "part") {
            close_version();
            project.parts.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()}, {record.integer<std::int64_t>()},
                                     {record.integer<std::int64_t>()}, {record.integer<std::uint64_t>()}, {}});
        } else if (in_parts && !sound.part && kind == "part-version" && !project.parts.empty()) {
            close_version();
            auto& versions = project.parts.back().versions;
            if (versions.size() == max_part_versions) throw Error(ErrorCode::limit, "A part has at most 32 versions");
            versions.push_back({{record.integer<std::uint64_t>()}, {}});
            version = &versions.back();
        } else if (format >= 40 && version && kind == "pattern-placement" && project.parts.back().track == pattern_row) {
            // Format 40: the pattern row has versions of its own.
            version->content.placements.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()}, {record.integer<std::int64_t>()}});
        } else if (version && kind == "source" && !track) {
            auto& stored = version->content.sources;
            stored.push_back({{record.integer<std::uint64_t>()}, record.name(), {record.integer<std::int64_t>()}, {}});
            source = &stored.back();
            control = nullptr;
        } else if (sound.open ? kind != "automation" && kind != "point" && kind != "insert" && kind != "insert-audio" && kind != "insert-label" &&
                                    kind != "insert-preset" && kind != "effects-bypass" && kind != "send" && kind != "audio-binding" &&
                                    kind != "instrument-label" && kind != "instrument-preset"
                              : in_parts && (!version || (kind != "note" && kind != "control" && kind != "point" && kind != "clip" && kind != "region" && kind != "automation" && kind != "asleep"))) {
            throw Error(ErrorCode::format, "Unexpected record in the parts section");
        } else if (format >= 11 && kind == "automation" && (track || group || master) && !pattern_section) {
            // Formats 11+: an automation lane of the current track, group or master, followed by its points.
            auto& lanes = track ? track->automation : group ? group->automation : project.master_automation;
            if (lanes.size() >= max_automation_lanes) throw Error(ErrorCode::limit, "Too much automation");
            lanes.push_back({{record.integer<std::uint64_t>()}, record.name(), {}});
            lane = &lanes.back();
        } else if (format >= 37 && kind == "asleep" && track && !sound.open && !pattern_section) {
            // Format 37: a lane for the instrument of a sound that waits, after its type.
            auto& lanes = version ? track->automation : track->asleep;
            if (lanes.size() >= max_automation_lanes) throw Error(ErrorCode::limit, "Too much automation");
            auto type = record.name();
            lanes.push_back({{}, record.name(), {}, std::move(type)});
            lane = &lanes.back();
        } else if (format >= 11 && kind == "point" && lane) {
            if (lane->points.size() >= max_automation_points) throw Error(ErrorCode::limit, "Too much automation");
            lane->points.push_back(curve_point(record, format));
        } else if (format >= 22 && kind == "control" && source) {
            // Format 22 follows the notes of a source with its MIDI control lanes and their points.
            const auto id = decode_control(record.word());
            if (!id) throw Error(ErrorCode::format, "Unknown MIDI control");
            source->controls.push_back({*id, {}});
            control = &source->controls.back();
        } else if (kind == "point" && control) {
            control->points.push_back(curve_point(record, format));
        } else if (format >= 7 && kind == "pattern" && project.pattern_placements.empty()) {
            pattern_section = true;
            lane = nullptr;
            project.patterns.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                        {record.integer<std::int64_t>()}, {}});
            pattern = &project.patterns.back();
        } else if (format >= 7 && kind == "pattern-lane" && pattern) {
            pattern->lanes.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                      {record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()}});
        } else if (format >= 7 && kind == "pattern-placement") {
            pattern_section = true;
            pattern = nullptr;
            project.pattern_placements.push_back({{record.integer<std::uint64_t>()},
                                                  {record.integer<std::uint64_t>()},
                                                  {record.integer<std::int64_t>()}});
        } else if (pattern_section) {
            throw Error(ErrorCode::format, "Unexpected record in pattern section");
        } else if (format >= 8 && kind == "group") {
            if (project.groups.size() >= max_groups) throw Error(ErrorCode::limit, "Too many groups");
            project.groups.push_back({{record.integer<std::uint64_t>()}, record.name(), record.integer<int>()});
            group = &project.groups.back();
            track = nullptr;
            lane = nullptr;
        } else if (format >= 10 && kind == "master" && !master) {
            // Format 10 writes the master insert chain after the groups.
            master = true;
            track = nullptr;
            group = nullptr;
            lane = nullptr;
        } else if (format >= 8 && kind == "insert" && (track || group || master)) {
            auto& chain = track ? track->inserts : group ? group->inserts : project.master_inserts;
            if (chain.size() >= max_chain) throw Error(ErrorCode::limit, "Too many inserts");
            chain.push_back({{record.integer<std::uint64_t>()}, record.name(), record.integer<int>(), flag(record)});
            tagged = &chain.back().tags;
            if (format >= 10) {
                // Format 10 appends the processor effect configuration to every insert record.
                const auto stateful = record.integer<unsigned>();
                if (stateful > 1) throw Error(ErrorCode::format, "Expected an insert state flag");
                if (format >= 20 && record.more()) {
                    // Format 20 adds the key channel and its tap. Effects that listen to themselves omit them.
                    chain.back().key.channel = record.integer<std::uint64_t>();
                    chain.back().key.pre = flag(record);
                    // Format 25 adds the track whose notes play the effect. An effect without a key then writes zeros for it.
                    if (format >= 25 && record.more()) {
                        chain.back().notes = {record.integer<std::uint64_t>()};
                        if (!chain.back().notes.value) throw Error(ErrorCode::format, "Expected a note source");
                    }
                    if (!chain.back().key.channel && !chain.back().notes.value)
                        throw Error(ErrorCode::format, "Expected an insert key channel");
                }
                if (stateful) {
                    record.end();
                    auto device = next(stream);
                    if (device.word() != "insert-device") throw Error(ErrorCode::format, "Expected insert device state");
                    chain.back().state = sound.open ? read_device(device, stream, sound_bytes, max_waiting_sound_bytes)
                                                    : read_device(device, stream, device_bytes);
                    device.end();
                    bound = &chain.back().state;
                    continue;
                }
            }
        } else if (format >= 32 && kind == "effects-bypass" && (track || group || master)) {
            // Format 32 marks a channel whose whole effect chain is bypassed.
            auto& bypass = track ? track->effects_bypass : group ? group->effects_bypass : project.master_effects_bypass;
            if (std::exchange(bypass, true)) throw Error(ErrorCode::format, "Repeated effects bypass");
        } else if (format >= 29 && kind == "insert-audio" && bound) {
            // Format 29 follows an effect with the audio that is bound to it.
            read_binding(*bound);
            record.end();
            continue;
        } else if (format >= 34 && (kind == "insert-label" || kind == "insert-preset") && tagged) {
            // Format 34 ends an insert with its label and the name of its last preset, each with the marks of the settings.
            read_tag(kind == "insert-label" ? tagged->label : tagged->preset);
        } else if (group || master) {
            throw Error(ErrorCode::format, "Unexpected record in group section");
        } else if (format >= 9 && kind == "lane" && track && !arranged) {
            arranged = true;
            track->parent = {record.integer<std::uint64_t>()};
            if (format == 9) {
                // Format 9 stored one whole-file placement per track. Map it to a region.
                const AudioAssetId asset{record.integer<std::uint64_t>()};
                const Tick start{record.integer<std::int64_t>()};
                if (asset.value) {
                    const auto* media = find_asset(project, asset);
                    if (!media) throw Error(ErrorCode::invalid, "Track audio is absent from the manifest");
                    if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Entity ID space exhausted");
                    track->regions.push_back({{project.next_id++}, asset, start, 0, media->metadata.frames});
                } else if (start.value != 0) throw Error(ErrorCode::invalid, "Empty audio region has an offset");
            }
        } else if (format >= 10 && kind == "region" && track) {
            if (track->regions.size() >= max_audio_regions) throw Error(ErrorCode::limit, "Too many audio regions");
            track->regions.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()},
                                      {record.integer<std::int64_t>()}, record.integer<std::uint64_t>(),
                                      record.integer<std::uint64_t>()});
            if (format >= 12) {
                // Format 12 appends the fade-in and fade-out lengths in asset frames.
                track->regions.back().fade_in = record.integer<std::uint64_t>();
                track->regions.back().fade_out = record.integer<std::uint64_t>();
            }
            if (format >= 13) {
                // Format 13 appends gain, muted, reversed and colour.
                auto& item = track->regions.back();
                item.gain = record.integer<int>();
                item.muted = record.integer<int>() != 0;
                item.reversed = record.integer<int>() != 0;
                item.colour = record.integer<std::uint32_t>();
            }
            // Format 14 appends the item group.
            if (format >= 14) track->regions.back().group = record.integer<std::uint32_t>();
            // Format 15 appends the take gain.
            if (format >= 15) track->regions.back().take_gain = record.integer<int>();
            // Format 16 appends the active take position and the alternate takes as ASSET OFFSET GAIN triples.
            if (format >= 16) {
                auto& item = track->regions.back();
                item.take = record.integer<std::uint32_t>();
                const auto takes = record.integer<std::uint32_t>();
                if (takes >= max_audio_takes) throw Error(ErrorCode::limit, "Too many audio takes");
                for (std::uint32_t i = 0; i < takes; ++i)
                    item.takes.push_back({{record.integer<std::uint64_t>()}, record.integer<std::uint64_t>(), record.integer<int>()});
            }
            // Format 21 appends stretch and pitch. Regions that play their source unchanged omit them.
            if (format >= 21 && record.more()) {
                track->regions.back().stretch = record.integer<std::uint32_t>();
                track->regions.back().pitch = record.integer<int>();
            }
            // Format 30 appends the snap point, after stretch and pitch. Regions without one omit it.
            if (format >= 30 && record.more()) track->regions.back().snap = record.integer<std::uint64_t>();
        } else if (format >= 8 && kind == "route" && track && !routed) {
            routed = true;
            track->output = {record.integer<std::uint64_t>()};
            if (format < 24) {
                // One unnamed send after the fader. A level without a destination was never heard.
                const GroupId destination{record.integer<std::uint64_t>()};
                const auto gain = record.integer<int>();
                if (destination.value) {
                    if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Entity ID space exhausted");
                    track->sends.push_back({{project.next_id++}, destination, gain});
                }
            }
        } else if (format >= 24 && kind == "send" && track) {
            if (track->sends.size() >= max_sends) throw Error(ErrorCode::limit, "Too many sends");
            track->sends.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()},
                                    record.integer<int>(), flag(record), flag(record)});
        } else if (format >= 3 && kind == "tempo" && project.meters.empty() && !source && !track) {
            if (project.tempos.size() == max_timing_points) throw Error(ErrorCode::limit, "Too many tempo points");
            const TempoPointId id{record.integer<std::uint64_t>()};
            const Tick start{record.integer<std::int64_t>()};
            const auto milli_bpm = record.integer<unsigned>();
            bool ramp = false;
            if (format >= 17 && record.more()) {
                const auto value = record.integer<unsigned>();
                if (value > 1) throw Error(ErrorCode::format, "Expected a binary tempo ramp flag");
                ramp = value == 1;
            }
            project.tempos.push_back({id, start, milli_bpm, ramp});
        } else if (format >= 3 && kind == "meter" && !source && !track) {
            if (project.meters.size() == max_timing_points) throw Error(ErrorCode::limit, "Too many meter points");
            project.meters.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::int64_t>()},
                                      {record.integer<unsigned>(), record.integer<unsigned>()}});
        } else if (format >= 18 && kind == "marker" && !source && !track) {
            // Format 18 writes named sections between the meter points and the sources.
            if (project.markers.size() == max_markers) throw Error(ErrorCode::limit, "Too many markers");
            project.markers.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                       {record.integer<std::int64_t>()}, {record.integer<std::int64_t>()}});
        } else if (format >= 28 && kind == "relation" && !source && !track) {
            // Format 28 writes what is known about pairs of tracks between the sections and the sources.
            if (project.relations.size() == max_relations) throw Error(ErrorCode::limit, "Too many relations");
            Relation relation;
            relation.id = {record.integer<std::uint64_t>()};
            relation.kind = item_named<RelationKind>(relation_kinds, record.word());
            relation.from = {record.integer<std::uint64_t>()};
            relation.to = {record.integer<std::uint64_t>()};
            relation.state = item_named<RelationState>(relation_states, record.word());
            relation.author = item_named<RelationAuthor>(relation_authors, record.word());
            relation.note = record.name();
            if (record.more())
                relation.measured = {{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()}, record.integer<std::int64_t>(), flag(record),
                                     record.integer<unsigned>(), record.integer<unsigned>(), record.integer<std::uint64_t>(),
                                     record.integer<std::uint64_t>(), record.integer<unsigned>()};
            project.relations.push_back(std::move(relation));
        } else if (format >= 38 && kind == "script" && !source && !track) {
            // Format 38 writes the saved scripts after the relations, each with its text in pieces.
            if (project.scripts.size() == max_scripts) throw Error(ErrorCode::limit, "Too many scripts");
            SavedScript script;
            script.id = {record.integer<std::uint64_t>()};
            script.name = record.name();
            script.runtime = record.name();
            script.seed = record.integer<std::uint64_t>();
            script.results = {record.integer<std::uint64_t>(), record.integer<std::uint64_t>(), record.integer<std::uint64_t>(), record.integer<std::uint64_t>()};
            project.scripts.push_back(std::move(script));
        } else if (format >= 38 && (kind == "script-arguments" || kind == "script-source") && !project.scripts.empty() && !source && !track) {
            const bool arguments = kind == "script-arguments";
            auto& text = arguments ? project.scripts.back().arguments : project.scripts.back().source;
            text += unescape_lines(record.name());
            if (text.size() > (arguments ? max_script_argument_bytes : max_script_bytes)) throw Error(ErrorCode::limit, "A script is too long");
        } else if (format >= 35 && kind == "midi-output" && track && track->clips.empty() && track->midi_output == MidiOutputRoute{}) {
            track->midi_output = {record.name(), record.name(), record.integer<unsigned>(), record.integer<unsigned>(),
                                  record.integer<unsigned>(), record.integer<unsigned>()};
            if (track->midi_output.device.empty()) throw Error(ErrorCode::format, "Missing MIDI output");
        } else if (format >= 33 && kind == "midi-input" && track && track->clips.empty() && track->midi == MidiRoute{}) {
            track->midi = {record.name(), record.name(), record.integer<unsigned>()};
        } else if (format >= 28 && kind == "role" && track && track->clips.empty()) {
            track->role = item_named<TrackRole>(track_roles, record.word());
        } else if (format >= 34 && (kind == "instrument-label" || kind == "instrument-preset") && track && track->clips.empty()) {
            read_tag(kind == "instrument-label" ? track->instrument_tags.label : track->instrument_tags.preset);
        } else if (format >= 31 && kind == "input" && track && track->clips.empty()) {
            // Format 31 names the input that a track records from.
            const auto first = record.integer<unsigned>(), channels = record.integer<unsigned>();
            const auto armed = flag(record), monitor = flag(record);
            track->input = {first, channels, armed, monitor};
        } else if (format >= 2 && kind == "source" && !track) {
            project.sources.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                       {record.integer<std::int64_t>()}, {}});
            source = &project.sources.back();
            control = nullptr;
        } else if (kind == "track") {
            control = nullptr;
            project.tracks.push_back({{record.integer<std::uint64_t>()}, record.name(), {}});
            routed = arranged = false;
            track = &project.tracks.back();
            lane = nullptr;
            if (format >= 4) {
                track->mix = {record.integer<int>(), record.integer<int>(), flag(record), flag(record)};
            }
            if (format >= 5) track->instrument = read_device(record, stream, device_bytes);
            else if (format == 4) track->instrument = legacy::read_instrument(record);
            else track->instrument = {std::string(legacy::instrument_id(0)), 1};
            // Format 27 appends the polarity of a track that inverts it.
            if (format >= 27 && record.more()) track->mix.inverted = flag(record);
            source = nullptr;
        } else if (format >= 6 && kind == "audio-binding" && track && track->clips.empty()) {
            read_binding(track->instrument);
        } else if (kind == "clip" && track) {
            MidiClip clip{{record.integer<std::uint64_t>()}, record.name(),
                          {record.integer<std::int64_t>()}, {record.integer<std::int64_t>()}, {}};
            if (format == 1) {
                clip.source = {project.next_source_id++};
                project.sources.push_back({clip.source, clip.name, clip.length, {}});
                source = &project.sources.back();
            } else {
                clip.source = {record.integer<std::uint64_t>()};
            }
            track->clips.push_back(std::move(clip));
        } else if (kind == "note" && source) {
            source->notes.push_back({{record.integer<std::uint64_t>()},
                                  {{record.integer<std::int64_t>()}, {record.integer<std::int64_t>()},
                                   record.integer<unsigned>(), record.integer<unsigned>()}});
        } else {
            throw Error(ErrorCode::format, "Unknown record or missing owner");
        }
        record.end();
    }
    validate(project);
    return project;
}

} // namespace

Project read_project(std::istream& stream, unsigned* format) {
    auto header = next(stream);
    if (header.word() != "KJ-PROJECT") throw Error(ErrorCode::format, "Unknown project signature");
    const auto version = header.integer<unsigned>();
    header.end();
    // Historical decoders map to the canonical model before a project can be used or saved.
    if (version < 1 || version > project_format_version)
        throw Error(ErrorCode::version, "Unsupported project format version");
    auto project = read_records(stream, version);
    if (format) *format = version;
    return project;
}

void write_project(std::ostream& stream, const Project& project) {
    validate(project);
    auto emit = [&](auto&& write) {
        std::ostringstream line;
        line.imbue(std::locale::classic());
        write(line);
        const auto text = std::move(line).str();
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!stream) throw Error(ErrorCode::io, "Project write failed");
    };
    emit([&](auto& line) {
        line << "KJ-PROJECT " << project_format_version << "\nproject "
             << std::quoted(project.name) << ' ' << project.next_id << ' ' << project.next_source_id
             << ' ' << project.next_timing_id << ' ' << project.master_gain << '\n';
    });
#ifdef KJ_PERSISTENCE_TEST
    stream.flush();
    storage_checkpoint("partial-payload");
#endif
    emit([&](auto& line) {
        line << "assets 1 " << project.next_asset_id << ' ' << project.assets.size() << '\n';
    });
    for (const auto& asset : project.assets) {
        const auto& media = asset.metadata;
        emit([&](auto& line) {
            line << "audio-asset " << asset.id.value << ' ' << std::quoted(asset.name) << ' '
                 << media.digest << ' ' << media.media_type << ' ' << media.bytes << ' '
                 << media.rate << ' ' << media.channels << ' ' << media.frames;
            if (const auto& tempo = asset.tempo)
                line << ' ' << tempo->milli_bpm << ' ' << tempo->first_beat << ' ' << tempo->beats_per_bar;
            line << '\n';
        });
    }
    for (const auto& point : project.tempos)
        emit([&](auto& line) {
            line << "tempo " << point.id.value << ' ' << point.start.value << ' ' << point.milli_bpm;
            if (point.ramp) line << " 1";
            line << '\n';
        });
    for (const auto& point : project.meters)
        emit([&](auto& line) {
            line << "meter " << point.id.value << ' ' << point.start.value << ' ' << point.meter.numerator
                 << ' ' << point.meter.denominator << '\n';
        });
    for (const auto& marker : project.markers)
        emit([&](auto& line) {
            line << "marker " << marker.id.value << ' ' << std::quoted(marker.name) << ' ' << marker.start.value
                 << ' ' << marker.length.value << '\n';
        });
    for (const auto& relation : project.relations)
        emit([&](auto& line) {
            line << "relation " << relation.id.value << ' ' << name_of(relation.kind) << ' '
                 << relation.from.value << ' ' << relation.to.value << ' ' << name_of(relation.state) << ' '
                 << name_of(relation.author) << ' ' << std::quoted(relation.note);
            if (const auto& m = relation.measured)
                line << ' ' << m->from.value << ' ' << m->to.value << ' ' << m->delay_us << ' ' << m->inverted << ' ' << m->strength << ' ' << m->clarity
                     << ' ' << m->start << ' ' << m->frames << ' ' << m->version;
            line << '\n';
        });
    for (const auto& script : project.scripts) {
        const auto& made = script.results;
        emit([&](auto& line) {
            line << "script " << script.id.value << ' ' << std::quoted(script.name) << ' ' << std::quoted(script.runtime) << ' ' << script.seed << ' '
                 << made.first << ' ' << made.end << ' ' << made.first_source << ' ' << made.end_source << '\n';
        });
        constexpr std::size_t piece = 240; // Both ways of quoting can double a byte, and the record holds 1,024.
        for (const auto& [kind, text] : {std::pair{"script-arguments", &script.arguments}, {"script-source", &script.source}})
            for (const auto part : text_pieces(*text, piece))
                emit([&](auto& line) { line << kind << ' ' << std::quoted(escape_lines(part)) << '\n'; });
    }
    const auto curve_points = [&](const std::vector<AutomationPoint>& points) {
        for (const auto& point : points)
            emit([&](auto& line) {
                line << "point " << point.at.value << ' ' << point.value;
                if (point.curve) line << ' ' << point.curve;
                line << '\n';
            });
    };
    const auto write_sources = [&](const std::vector<MidiSource>& list) {
        for (const auto& source : list) {
            emit([&](auto& line) {
                line << "source " << source.id.value << ' ' << std::quoted(source.name) << ' ' << source.length.value << '\n';
            });
            for (const auto& [id, data] : source.notes) {
                emit([&](auto& line) {
                    line << "note " << id.value << ' ' << data.start.value << ' ' << data.duration.value
                         << ' ' << data.pitch << ' ' << data.velocity << '\n';
                });
            }
            for (const auto& lane : source.controls) {
                emit([&](auto& line) { line << "control " << control_name(lane.control) << '\n'; });
                curve_points(lane.points);
            }
        }
    };
    write_sources(project.sources);
    const auto device_body = [&](const DeviceState& device) { write_device_body(device, emit); };
    const auto write_device = [&](std::string_view kind, const DeviceState& device) {
        emit([&](auto& line) {
            line << kind << ' ' << std::quoted(device.type) << ' ' << device.schema << ' ' << device.parameters.size()
                 << ' ' << device.opaque.size() << '\n';
        });
        device_body(device);
    };
    const auto write_tags = [&](std::string_view owner, const DeviceTags& tags) {
        const auto write = [&](std::string_view name, const DeviceTag& tag) {
            if (!tag.text.empty())
                emit([&](auto& line) {
                    line << owner << '-' << name << ' ' << std::quoted(tag.text) << ' ' << tag.mark.readable << ' ' << tag.mark.hidden << '\n';
                });
        };
        write("label", tags.label);
        write("preset", tags.preset);
    };
    const auto write_insert = [&](const Insert& slot) {
        emit([&](auto& line) {
            line << "insert " << slot.id.value << ' ' << std::quoted(slot.type) << ' '
                 << slot.value << ' ' << slot.bypass << ' ' << !slot.state.type.empty();
            if (slot.key.channel || slot.notes.value) line << ' ' << slot.key.channel << ' ' << slot.key.pre;
            if (slot.notes.value) line << ' ' << slot.notes.value;
            line << '\n';
        });
        if (!slot.state.type.empty()) write_device("insert-device", slot.state);
        for (const auto& binding : slot.state.audio_bindings)
            emit([&](auto& line) { line << "insert-audio " << binding.id << ' ' << binding.asset.value << '\n'; });
        write_tags("insert", slot.tags);
    };
    const auto inserts = [&](const std::vector<Insert>& slots, bool bypass) {
        if (bypass) emit([](auto& line) { line << "effects-bypass\n"; });
        for (const auto& slot : slots) write_insert(slot);
    };
    const auto automation = [&](const std::vector<Automation>& lanes) {
        for (const auto& item : lanes) {
            emit([&](auto& line) {
                if (item.instrument.empty()) line << "automation " << item.slot.value;
                else line << "asleep " << std::quoted(item.instrument);
                line << ' ' << std::quoted(item.parameter) << '\n';
            });
            curve_points(item.points);
        }
    };
    const auto write_regions = [&](const std::vector<AudioRegion>& regions) {
        for (const auto& region : regions)
            emit([&](auto& line) {
                line << "region " << region.id.value << ' ' << region.asset.value << ' ' << region.start.value << ' '
                     << region.offset << ' ' << region.frames << ' ' << region.fade_in << ' ' << region.fade_out << ' '
                     << region.gain << ' ' << region.muted << ' ' << region.reversed << ' ' << region.colour << ' ' << region.group << ' ' << region.take_gain << ' ' << region.take << ' '
                     << region.takes.size();
                for (const auto& take : region.takes) line << ' ' << take.asset.value << ' ' << take.offset << ' ' << take.gain;
                if (region.stretch != unit_stretch || region.pitch || region.snap) line << ' ' << region.stretch << ' ' << region.pitch;
                if (region.snap) line << ' ' << region.snap;
                line << '\n';
            });
    };
    const auto write_clips = [&](const std::vector<MidiClip>& clips) {
        for (const auto& clip : clips)
            emit([&](auto& line) {
                line << "clip " << clip.id.value << ' ' << std::quoted(clip.name) << ' '
                     << clip.start.value << ' ' << clip.length.value << ' ' << clip.source.value << '\n';
            });
    };
    const auto write_sends = [&](const std::vector<Send>& sends) {
        for (const auto& send : sends)
            emit([&](auto& line) {
                line << "send " << send.id.value << ' ' << send.destination.value << ' ' << send.gain << ' ' << send.pre
                     << ' ' << send.enabled << '\n';
            });
    };
    const auto write_bindings = [&](const DeviceState& device) {
        for (const auto& binding : device.audio_bindings)
            emit([&](auto& line) { line << "audio-binding " << binding.id << ' ' << binding.asset.value << '\n'; });
    };
    for (const auto& track : project.tracks) {
        const auto& device = track.instrument;
        emit([&](auto& line) {
            line << "track " << track.id.value << ' ' << std::quoted(track.name)
                 << ' ' << track.mix.gain << ' ' << track.mix.pan << ' ' << track.mix.mute << ' ' << track.mix.solo
                 << ' ' << std::quoted(device.type) << ' ' << device.schema << ' ' << device.parameters.size()
                 << ' ' << device.opaque.size();
            if (track.mix.inverted) line << " 1";
            line << '\n';
        });
        device_body(device);
        write_bindings(device);
        write_tags("instrument", track.instrument_tags);
        if (const auto& port = track.midi_output; !port.device.empty())
            emit([&](auto& line) { line << "midi-output " << std::quoted(port.device) << ' ' << std::quoted(port.name)
                << ' ' << port.channel << ' ' << port.msb << ' ' << port.lsb << ' ' << port.program << '\n'; });
        if (track.midi != MidiRoute{})
            emit([&](auto& line) { line << "midi-input " << std::quoted(track.midi.input) << ' '
                << std::quoted(track.midi.name) << ' ' << track.midi.channel << '\n'; });
        if (track.role != TrackRole::none)
            emit([&](auto& line) { line << "role " << name_of(track.role) << '\n'; });
        if (track.input != TrackInput{})
            emit([&](auto& line) {
                line << "input " << track.input.first << ' ' << track.input.channels << ' ' << track.input.armed << ' '
                     << track.input.monitor << '\n';
            });
        if (track.parent.value)
            emit([&](auto& line) { line << "lane " << track.parent.value << '\n'; });
        write_regions(track.regions);
        if (track.output.value)
            emit([&](auto& line) { line << "route " << track.output.value << '\n'; });
        write_sends(track.sends);
        inserts(track.inserts, track.effects_bypass);
        write_clips(track.clips);
        automation(track.automation);
        automation(track.asleep);
    }
    for (const auto& group : project.groups) {
        emit([&](auto& line) {
            line << "group " << group.id.value << ' ' << std::quoted(group.name) << ' ' << group.gain << '\n';
        });
        inserts(group.inserts, group.effects_bypass);
        automation(group.automation);
    }
    if (!project.master_inserts.empty() || !project.master_automation.empty() || project.master_effects_bypass) {
        emit([](auto& line) { line << "master\n"; });
        inserts(project.master_inserts, project.master_effects_bypass);
        automation(project.master_automation);
    }
    for (const auto& pattern : project.patterns) {
        emit([&](auto& line) {
            line << "pattern " << pattern.id.value << ' ' << std::quoted(pattern.name) << ' '
                 << pattern.length.value << '\n';
        });
        for (const auto& lane : pattern.lanes)
            emit([&](auto& line) {
                line << "pattern-lane " << lane.id.value << ' ' << std::quoted(lane.name) << ' '
                     << lane.track.value << ' ' << lane.source.value << '\n';
            });
    }
    const auto write_placements = [&](const std::vector<PatternPlacement>& placements) {
        for (const auto& placement : placements)
            emit([&](auto& line) {
                line << "pattern-placement " << placement.id.value << ' ' << placement.pattern.value
                     << ' ' << placement.start.value << '\n';
            });
    };
    write_placements(project.pattern_placements);
    for (const auto& variant : project.part_variants)
        emit([&](auto& line) {
            line << "part-variant " << variant.id.value << ' ' << std::quoted(variant.name) << ' ' << variant.colour << ' ' << variant.away << '\n';
        });
    for (const auto& part : project.parts) {
        emit([&](auto& line) {
            line << "part " << part.id.value << ' ' << part.track.value << ' ' << part.start.value << ' '
                 << part.length.value << ' ' << part.active.value << '\n';
        });
        for (const auto& version : part.versions) {
            emit([&](auto& line) { line << "part-version " << version.variant.value << '\n'; });
            write_sources(version.content.sources);
            write_regions(version.content.regions);
            write_clips(version.content.clips);
            automation(version.content.automation);
            write_placements(version.content.placements);
        }
    }
    for (const auto& sound : project.sounds) {
        emit([&](auto& line) { line << "sound " << sound.id.value << ' ' << sound.channel << ' ' << sound.active.value << '\n'; });
        const auto playing = sound_of(project, sound.channel);
        std::vector<std::pair<VariantId, const SoundContent*>> written{{sound.active, &playing}};
        // Most of a sound equals the one that plays. The version that has the same is named instead.
        const auto same = [&](const auto& has) {
            const auto found = std::ranges::find_if(written, [&](const auto& entry) { return has(*entry.second); });
            return found == written.end() ? std::optional<VariantId>{} : found->first;
        };
        for (const auto& [variant, content] : sound.versions) {
            emit([&](auto& line) { line << "sound-version " << variant.value << '\n'; });
            emit([&](auto& line) {
                line << "sound-mixer " << content->gain << ' ' << content->pan << ' ' << content->inverted << ' ' << content->output.value << '\n';
            });
            if (const auto equal = same([&](const SoundContent& other) {
                    return other.instrument == content->instrument && other.instrument_tags == content->instrument_tags; })) {
                emit([&](auto& line) { line << "same-instrument " << equal->value << '\n'; });
            } else {
                write_device("sound-instrument", content->instrument);
                write_bindings(content->instrument);
                write_tags("instrument", content->instrument_tags);
            }
            write_sends(content->sends);
            if (content->effects_bypass) emit([](auto& line) { line << "effects-bypass\n"; });
            for (const auto& slot : content->inserts) {
                const auto equal = same([&](const SoundContent& other) { return std::ranges::find(other.inserts, slot) != other.inserts.end(); });
                if (equal) emit([&](auto& line) { line << "same-insert " << slot.id.value << ' ' << equal->value << '\n'; });
                else write_insert(slot);
            }
            for (const auto& item : content->automation) {
                const auto equal = same([&](const SoundContent& other) { return std::ranges::find(other.automation, item) != other.automation.end(); });
                if (equal)
                    emit([&](auto& line) { line << "same-automation " << item.slot.value << ' ' << std::quoted(item.parameter) << ' ' << equal->value << '\n'; });
                else automation({item});
            }
            written.emplace_back(variant, &*content);
        }
    }
    for (const auto& kept : project.kept_audio)
        emit([&](auto& line) { line << "kept-audio " << kept.variant.value << ' ' << kept.asset.value << ' ' << kept.time << '\n'; });
    stream.write("end\n", 4);
    if (!stream) throw Error(ErrorCode::io, "Project write failed");
}

} // namespace kj
