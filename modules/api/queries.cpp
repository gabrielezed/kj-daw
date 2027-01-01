#include <kj/part_contents.hpp>
#include <kj/queries.hpp>
#include <kj/sound_settings.hpp>

#include "json.hpp"
#include "typed_input.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <sstream>

namespace kj {
namespace {
using namespace typed_input;

constexpr std::array queries{
    ProjectQuery{"tracks", ""},
    ProjectQuery{"clips", "track:trackId"},
    ProjectQuery{"notes", "clip:clipId"},
    ProjectQuery{"sources", ""},
    ProjectQuery{"source_notes", "source:sourceId"},
    ProjectQuery{"source_controls", "source:sourceId"},
    ProjectQuery{"tempos", ""},
    ProjectQuery{"meters", ""},
    ProjectQuery{"markers", ""},
    ProjectQuery{"relations", ""},
    ProjectQuery{"connections", "track:trackId"},
    ProjectQuery{"scripts", ""},
    ProjectQuery{"script_text", "script:scriptId"},
    ProjectQuery{"script_results", "script:scriptId"},
    ProjectQuery{"variants", ""},
    ProjectQuery{"variant_parts", ""},
    ProjectQuery{"variant_content", "part:partId"},
    ProjectQuery{"variant_sounds", ""},
    ProjectQuery{"variant_sound_content", "sound:partId"},
    ProjectQuery{"variant_sound_differences", "sound:partId"},
    ProjectQuery{"production", ""},
    ProjectQuery{"devices", ""},
    ProjectQuery{"assets", ""},
    ProjectQuery{"resources", ""},
    ProjectQuery{"instruments", ""},
    ProjectQuery{"routing", ""},
    ProjectQuery{"inserts", "channel:channelId? filter:string?"},
    ProjectQuery{"patterns", ""},
    ProjectQuery{"pattern_lanes", "pattern:patternId"},
    ProjectQuery{"pattern_placements", ""},
    ProjectQuery{"ordinary_clips", "track:trackId"},
    ProjectQuery{"automation", "channel:channelId?"},
    ProjectQuery{"timing", "tick:tick sample_rate_hz:u32?"},
    ProjectQuery{"device_type", "type:string filter:string?"},
    ProjectQuery{"device_operation", "channel:channelId slot:slotId operation:string arguments:string"},
    ProjectQuery{"device_values", "channel:channelId slot:slotId filter:string?"},
    ProjectQuery{"instrument_from_item", "region:audioRegionId type:string offset:u32? frames:u32? slices:u32?"},
    ProjectQuery{"device_value_for_text", "channel:channelId slot:slotId parameter:string text:string"},
    ProjectQuery{"notes_outside_key", "track:trackId key:string scale:string offset:u32? limit:u32?"},
    ProjectQuery{"notes_key", "section:string? start:tick? end:tick? tracks:string?"},
};

template<class Item>
Value one(Item item) {
    if constexpr (std::is_same_v<Item, bool> || std::is_same_v<Item, double> || std::is_same_v<Item, std::string>) return {std::move(item)};
    else if constexpr (std::is_same_v<Item, Value>) return item;
    else if constexpr (std::is_same_v<Item, ValueList> || std::is_same_v<Item, ValueMap>) return {std::move(item)};
    else if constexpr (std::is_convertible_v<Item, std::string_view>) return {std::string(std::string_view(item))};
    else return {static_cast<std::int64_t>(item)};
}
Value id(std::uint64_t value) { return {value}; }
Value at(Tick tick) { return {tick.value}; }

template<class... Items>
ValueMap table(std::pair<const char*, Items>... fields) {
    ValueMap map;
    map.reserve(sizeof...(fields));
    (map.emplace_back(fields.first, one(std::move(fields.second))), ...);
    return map;
}
template<class Item>
std::pair<const char*, Item> field(const char* name, Item item) { return {name, std::move(item)}; }

Value value_of(const Json& json) {
    switch (json.kind) {
    case Json::Kind::null: return {};
    case Json::Kind::boolean: return {json.flag};
    case Json::Kind::string: return {json.text};
    case Json::Kind::number: {
        const auto *first = json.text.data(), *last = first + json.text.size();
        std::int64_t whole{};
        if (const auto parsed = std::from_chars(first, last, whole); parsed.ec == std::errc{} && parsed.ptr == last) return {whole};
        double number{};
        if (std::from_chars(first, last, number).ec != std::errc{}) throw Error(ErrorCode::format, "A number is out of range");
        return {number};
    }
    case Json::Kind::array: {
        ValueList items;
        items.reserve(json.items.size());
        for (const auto& item : json.items) items.push_back(value_of(item));
        return {std::move(items)};
    }
    case Json::Kind::object: {
        ValueMap members;
        members.reserve(json.members.size());
        for (const auto& [name, item] : json.members) members.emplace_back(name, value_of(item));
        return {std::move(members)};
    }
    }
    return {};
}

// What one of the JSON writers of the API reports, as a value.
template<class Write>
Value written(Write&& write) {
    std::ostringstream text;
    write(text);
    return value_of(parse_json(text.str()));
}

Value* member(Value& value, std::string_view name) {
    if (auto* fields = std::get_if<ValueMap>(&value.data))
        for (auto& [key, item] : *fields) if (key == name) return &item;
    return nullptr;
}

// The JSON writers give IDs as text.
void restore_id(Value& value) {
    const auto* text = std::get_if<std::string>(&value.data);
    std::uint64_t number{};
    if (text && std::from_chars(text->data(), text->data() + text->size(), number).ec == std::errc{}) value.data = number;
}

template<class Items, class Convert>
QueryRows rows_of(const Items& items, Convert convert) {
    return {items.size(), [&items, convert](std::size_t index) { return Value{convert(items[index])}; }};
}

template<class Items, class Convert>
QueryRows rows_of(Items&& items, Convert convert) requires(!std::is_lvalue_reference_v<Items>) {
    auto held = std::make_shared<const std::remove_cvref_t<Items>>(std::move(items));
    return {held->size(), [held, convert](std::size_t index) { return Value{convert((*held)[index])}; }};
}

ValueMap clip_row(const MidiClip& clip) {
    return table(field("id", id(clip.id.value)), field("name", clip.name), field("start", at(clip.start)),
                 field("length", at(clip.length)), field("sourceId", id(clip.source.value)));
}

ValueMap note_row(const Note& note) {
    return table(field("id", id(note.id.value)), field("start", at(note.data.start)), field("duration", at(note.data.duration)),
                 field("pitch", note.data.pitch), field("velocity", note.data.velocity));
}

template<class Write>
Value device_with_audio(Write&& write) {
    auto device = written(std::forward<Write>(write));
    if (auto* bindings = member(device, "audioBindings"))
        for (auto& binding : std::get<ValueMap>(bindings->data)) restore_id(binding.second);
    return device;
}

// ADR-105: the label and the last preset of a device, when it has them.
void add_tags(ValueMap& row, const DeviceTags& tags, const DeviceState& state, int value = 0) {
    if (tags.empty()) return;
    auto found = written([&](std::ostream& out) {
        out << "{\"tags\":true";
        write_device_tags(out, tags, settings_mark(state, value));
        out << '}';
    });
    for (auto& [name, item] : std::get<ValueMap>(found.data))
        if (name != "tags") row.emplace_back(name, std::move(item));
}

QueryRows track_devices(const Project& project, const DeviceCatalog& devices, bool historical, bool include_audio) {
    return rows_of(project.tracks, [&devices, historical, include_audio](const Track& track) {
        auto instrument = device_with_audio([&](std::ostream& out) { write_instrument_state(out, devices, track.instrument, historical, include_audio); });
        if (!historical) add_tags(std::get<ValueMap>(instrument.data), track.instrument_tags, track.instrument);
        return table(field("id", id(track.id.value)), field("name", track.name), field("role", name_of(track.role)),
                     field("recording", table(field("input", track.input.first), field("channels", track.input.channels),
                                              field("armed", track.input.armed), field("monitor", track.input.monitor))),
                     field("instrument", std::move(instrument)),
                     field("midiOutput", track.midi_output.device),
                     field("midiOutputName", track.midi_output.name),
                     field("midiOutputChannel", track.midi_output.channel),
                     field("bankMsb", track.midi_output.msb),
                     field("bankLsb", track.midi_output.lsb),
                     field("program", track.midi_output.program),
                     field("midiInput", track.midi.input), field("midiName", track.midi.name), field("midiChannel", track.midi.channel),
                     field("mixer", table(field("gain", track.mix.gain), field("pan", track.mix.pan), field("mute", track.mix.mute),
                                          field("solo", track.mix.solo), field("inverted", track.mix.inverted))));
    });
}

ValueList inserts(const std::vector<Insert>& chain, const DeviceCatalog& devices) {
    ValueList values;
    for (const auto& slot : chain) {
        const bool processor = !slot.state.type.empty();
        const auto* provider = processor ? devices.processor_effect(slot.type) : nullptr;
        const bool available = processor ? provider != nullptr : devices.effect(slot.type) != nullptr;
        auto item = table(field("id", id(slot.id.value)), field("type", slot.type), field("kind", processor ? "processor" : "kernel"),
                          field("value", slot.value), field("bypass", slot.bypass), field("available", available));
        add_tags(item, slot.tags, slot.state, slot.value);
        if (processor) {
            if (slot.key.channel || (provider && provider->key_input))
                item.emplace_back("key", Value{table(field("source", id(slot.key.channel)), field("pre", slot.key.pre))});
            if (slot.notes.value || (provider && provider->note_input))
                item.emplace_back("notes", Value{table(field("source", id(slot.notes.value)))});
            item.emplace_back("device", device_with_audio([&](std::ostream& out) { write_effect_state(out, slot.state, provider && !provider->audio_bindings.empty()); }));
        }
        values.push_back({std::move(item)});
    }
    return values;
}

ValueMap region_row(const Project& project, const AudioRegion& region) {
    // API-006: every persistent item property is readable, so agents can read before a write.
    // The active take is the region's own asset, offset and take gain; `takes` holds the alternates.
    ValueList takes;
    for (const auto& take : region.takes)
        takes.push_back({table(field("asset", id(take.asset.value)), field("offsetFrames", id(take.offset)), field("gain", take.gain))});
    return table(field("id", id(region.id.value)), field("asset", id(region.asset.value)), field("start", at(region.start)),
                 field("offsetFrames", id(region.offset)), field("frames", id(region.frames)), field("fadeIn", region.fade_in),
                 field("fadeOut", region.fade_out), field("gain", region.gain), field("muted", region.muted),
                 field("reversed", region.reversed), field("colour", region.colour), field("group", region.group),
                 field("takeGain", region.take_gain), field("stretch", region.stretch), field("pitch", region.pitch),
                 field("snapFrames", id(region.snap)), field("snap", at(region_anchor(project, region))),
                 field("playedFrames", id(played_frames(region))), field("take", region.take), field("takes", std::move(takes)),
                 field("levels", written([&](std::ostream& out) { write_item_levels(out, project, region); })));
}

ValueMap send_row(const Send& send) {
    return table(field("id", id(send.id.value)), field("destination", id(send.destination.value)), field("gain", send.gain),
                 field("pre", send.pre), field("enabled", send.enabled));
}

ValueMap track_routing(const Project& project, const DeviceCatalog& devices, const Track& track) {
    ValueList regions, sends;
    for (const auto& region : track.regions) regions.push_back({region_row(project, region)});
    for (const auto& send : track.sends) sends.push_back({send_row(send)});
    const auto* lead = track.regions.empty() ? nullptr : &track.regions.front();
    const auto* first = track.sends.empty() ? nullptr : &track.sends.front(); // Clients from before ADR-076 read one send.
    return table(field("kind", "track"), field("id", id(track.id.value)), field("name", track.name), field("parent", id(track.parent.value)),
                 field("audioAsset", id(lead ? lead->asset.value : 0)),
                 field("audioStart", id(lead ? static_cast<std::uint64_t>(lead->start.value) : 0)), field("regions", std::move(regions)),
                 field("output", id(track.output.value)), field("send", id(first ? first->destination.value : 0)),
                 field("sendGain", first ? first->gain : 0), field("sends", std::move(sends)), field("effectsBypass", track.effects_bypass),
                 field("inserts", inserts(track.inserts, devices)));
}

// ADR-099: where every effect is, without its parameters. Tracks, then groups, then the master, each in chain order.
QueryRows insert_places(const Project& project, const DeviceCatalog& devices, std::optional<std::uint64_t> channel, std::string_view filter) {
    std::vector<ValueMap> rows;
    bool known = !channel;
    const auto add = [&](std::uint64_t owner, const char* kind, const std::string& name, const std::vector<Insert>& chain, bool bypass) {
        if (channel && *channel != owner) return;
        known = true;
        for (std::size_t i = 0; i < chain.size(); ++i) {
            const auto& slot = chain[i];
            const auto* processor = devices.processor_effect(slot.type);
            const auto* kernel = devices.effect(slot.type);
            const std::string label(processor ? processor->name : kernel ? kernel->name : std::string_view{});
            if (!contains_text(slot.type, filter) && !contains_text(label, filter)) continue;
            auto& row = rows.emplace_back(table(field("channel", id(owner)), field("kind", kind), field("channelName", name),
                                                field("slot", id(slot.id.value)), field("position", i), field("type", slot.type),
                                                field("name", label), field("bypass", slot.bypass)));
            if (bypass) row.emplace_back("effectsBypass", one(true)); // Then none of the chain sounds, whatever `bypass` says.
            if (slot.key.channel) row.emplace_back("key", id(slot.key.channel));
            if (slot.notes.value) row.emplace_back("notes", id(slot.notes.value));
            add_tags(row, slot.tags, slot.state, slot.value);
            if (!processor && !kernel) row.emplace_back("available", one(false));
        }
    };
    for (const auto& track : project.tracks) add(track.id.value, "track", track.name, track.inserts, track.effects_bypass);
    for (const auto& group : project.groups) add(group.id.value, "group", group.name, group.inserts, group.effects_bypass);
    add(0, "master", "Master", project.master_inserts, project.master_effects_bypass);
    if (!known) throw Error(ErrorCode::missing, "This track or group does not exist");
    return rows_of(std::move(rows), [](const ValueMap& row) { return row; });
}

// Tracks, then groups, then the master.
QueryRows routing(const Project& project, const DeviceCatalog& devices) {
    return {project.tracks.size() + project.groups.size() + 1, [&project, &devices](std::size_t index) -> Value {
        if (index < project.tracks.size()) return {track_routing(project, devices, project.tracks[index])};
        if (index == project.tracks.size() + project.groups.size())
            return {table(field("kind", "master"), field("id", id(0)), field("name", "Master"), field("gain", project.master_gain),
                          field("effectsBypass", project.master_effects_bypass), field("inserts", inserts(project.master_inserts, devices)))};
        const auto& group = project.groups[index - project.tracks.size()];
        return {table(field("kind", "group"), field("id", id(group.id.value)), field("name", group.name), field("gain", group.gain),
                      field("output", id(0)), field("effectsBypass", group.effects_bypass), field("inserts", inserts(group.inserts, devices)))};
    }};
}

struct AutomationLane { std::uint64_t channel; const char* kind; const Automation* lane; };

std::string automation_unit(const Project& project, const DeviceCatalog& devices, const AutomationLane& item) {
    std::span<const ParameterDescriptor> parameters;
    auto parameter = std::string_view(item.lane->parameter);
    if (const auto driven = instrument_parameter(*item.lane); !driven.empty()) {
        parameter = driven;
        const auto track = std::ranges::find(project.tracks, TrackId{item.channel}, &Track::id);
        const auto* provider = !item.lane->instrument.empty() ? devices.find(item.lane->instrument)
            : track == project.tracks.end() ? nullptr : devices.resolve(track->instrument);
        if (provider) parameters = provider->parameters;
    } else {
        if (!item.lane->slot.value) return parameter == "pan" ? "permille" : "centi-dB";
        const auto* chain = &project.master_inserts;
        for (const auto& track : project.tracks) if (track.id.value == item.channel) chain = &track.inserts;
        for (const auto& group : project.groups) if (group.id.value == item.channel) chain = &group.inserts;
        const auto slot = std::ranges::find(*chain, item.lane->slot, &Insert::id);
        const auto* provider = slot == chain->end() ? nullptr : devices.processor_effect(slot->type);
        if (provider) parameters = provider->parameters;
    }
    const auto found = std::ranges::find(parameters, parameter, &ParameterDescriptor::id);
    if (found == parameters.end() || found->scale == ParameterScale::normalized) return "millionths";
    return "thousandths" + (found->unit.empty() ? std::string() : " of " + std::string(found->unit));
}

// AUTO-001 lanes of every channel: tracks, then groups, then the master (channel 0).
QueryRows automation(const Project& project, const DeviceCatalog& devices, std::optional<std::uint64_t> channel) {
    std::vector<AutomationLane> lanes;
    for (const auto& track : project.tracks)
        for (const auto* list : {&track.automation, &track.asleep})
            for (const auto& lane : *list) lanes.push_back({track.id.value, "track", &lane});
    for (const auto& group : project.groups)
        for (const auto& lane : group.automation) lanes.push_back({group.id.value, "group", &lane});
    for (const auto& lane : project.master_automation) lanes.push_back({0, "master", &lane});
    if (channel) {
        if (*channel && std::ranges::find(project.tracks, TrackId{*channel}, &Track::id) == project.tracks.end() &&
            std::ranges::find(project.groups, GroupId{*channel}, &Group::id) == project.groups.end())
            throw Error(ErrorCode::missing, "Automation channel does not exist");
        std::erase_if(lanes, [&](const AutomationLane& lane) { return lane.channel != *channel; });
    }
    return rows_of(std::move(lanes), [&project, &devices](const AutomationLane& item) {
        ValueList points;
        for (const auto& point : item.lane->points) // The public form of this tick has always been text.
            points.push_back({table(field("tick", id(static_cast<std::uint64_t>(point.at.value))), field("value", point.value), field("curve", point.curve))});
        auto row = table(field("channelId", id(item.channel)), field("channelKind", item.kind), field("slotId", id(item.lane->slot.value)),
                         field("parameter", item.lane->parameter), field("unit", automation_unit(project, devices, item)), field("points", std::move(points)));
        // ADR-128: it does not play now. It returns with a sound that has this instrument.
        if (!item.lane->instrument.empty()) row.emplace_back("asleep", one(item.lane->instrument));
        return row;
    });
}

QueryRows sources(const Project& project) {
    std::map<SourceId, std::size_t> uses;
    for (const auto& track : project.tracks)
        for (const auto& clip : track.clips) ++uses[clip.source];
    for (const auto& pattern : project.patterns)
        for (const auto& lane : pattern.lanes) ++uses[lane.source];
    return rows_of(project.sources, [&project, uses = std::move(uses)](const MidiSource& source) {
        ValueList controls;
        for (const auto& lane : source.controls) controls.push_back({control_name(lane.control)});
        const auto count = uses.find(source.id);
        const auto placed = count == uses.end() ? std::size_t{0} : count->second;
        auto row = table(field("id", id(source.id.value)), field("name", source.name), field("length", at(source.length)),
                         field("uses", placed), field("noteCount", source.notes.size()), field("controls", std::move(controls)));
        // Clips of variants that are not playing need the source as well.
        if (!project.parts.empty())
            if (const auto waiting = source_uses(project, source.id) - placed) row.emplace_back("variantUses", one(waiting));
        return row;
    });
}

// The parameters that differ from the default state of the device.
ValueMap changed_parameters(const DeviceState& state, const DeviceState& defaults) {
    ValueMap changed;
    for (const auto& parameter : state.parameters)
        if (const auto* initial = device_value(defaults, parameter.id); !initial || *initial != parameter.value)
            changed.emplace_back(parameter.id, std::visit([](auto value) { return one(value); }, parameter.value));
    return changed;
}

// ADR-099: the instrument of every track, with only the parameters that differ from its defaults.
QueryRows instruments(const Project& project, const DeviceCatalog& devices) {
    return rows_of(project.tracks, [&devices](const Track& track) {
        const auto* provider = devices.resolve(track.instrument);
        const auto state = provider ? devices.effective(track.instrument, DeviceCatalog::Check::deferred) : track.instrument;
        const auto defaults = provider ? devices.defaults(provider->id) : DeviceState{};
        ValueMap audio;
        for (const auto& binding : state.audio_bindings) audio.emplace_back(binding.id, id(binding.asset.value));
        auto row = table(field("id", id(track.id.value)), field("name", track.name), field("type", state.type),
                         field("instrument", device_label(devices, track.instrument)),
                         field("parameters", changed_parameters(state, defaults)), field("audio", std::move(audio)));
        // Slice markers or the saved state of a plug-in, which no parameter shows.
        if (!(state.opaque == defaults.opaque)) row.emplace_back("ownState", one(true));
        add_tags(row, track.instrument_tags, track.instrument);
        return row;
    });
}

ValueMap item_instrument_row(const DeviceCatalog& devices, const ItemInstrumentRequest& request, const ItemInstrumentPlan& plan) {
    ValueList left_out;
    for (const auto& item : plan.instrument.left_out) left_out.push_back({table(field("what", item.what), field("why", item.why))});
    const auto& root = plan.instrument.root;
    return table(field("region", id(request.region.value)), field("type", plan.instrument.state.type), field("name", plan.name),
                 field("offset", id(plan.offset)), field("frames", id(plan.frames)),
                 field("root", root ? one(*root) : Value{}),
                 field("parameters", changed_parameters(plan.instrument.state, devices.defaults(plan.instrument.state.type))),
                 field("leftOut", std::move(left_out)));
}

// Joins the pages of a device read into one table.
template<class Write>
Value every_page(const char* container, const char* list, Write write) {
    Value whole;
    ValueList* items = nullptr;
    for (std::size_t offset = 0;;) {
        auto page = written([&](std::ostream& out) { write(out, offset); });
        const auto next = *member(page, "nextOffset");
        auto& found = std::get<ValueList>(member(container ? *member(page, container) : page, list)->data);
        if (items) {
            items->insert(items->end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        } else {
            whole = container ? std::move(*member(page, container)) : std::move(page);
            items = &std::get<ValueList>(member(whole, list)->data);
        }
        const auto* more = std::get_if<std::int64_t>(&next.data);
        if (!more) break;
        offset = static_cast<std::size_t>(*more);
    }
    std::erase_if(std::get<ValueMap>(whole.data), [](const auto& item) { return item.first == "total" || item.first == "offset" || item.first == "nextOffset"; });
    return whole;
}

ValueMap relation_row(const Project& project, const Relation& relation) {
    Value measured, heard;
    if (const auto& m = relation.measured)
        measured = {table(field("from", id(m->from.value)), field("to", id(m->to.value)), field("delayUs", m->delay_us), field("inverted", m->inverted),
                          field("clear", m->clear()), field("strength", m->strength), field("clarity", m->clarity), field("start", id(m->start)),
                          field("frames", id(m->frames)), field("version", m->version))};
    if (const auto now = heard_pair(project, relation)) heard = {table(field("delayUs", now->delay_us), field("inverted", now->inverted))};
    return table(field("id", id(relation.id.value)), field("kind", name_of(relation.kind)), field("from", id(relation.from.value)),
                 field("to", id(relation.to.value)), field("state", name_of(relation.state)),
                 field("author", name_of(relation.author)), field("note", relation.note),
                 field("measured", std::move(measured)), field("heard", std::move(heard)));
}

// ADR-093: everything one track is connected to. The stored relations come first, then what its place, routing and items say.
QueryRows connections(const Project& project, TrackId id_of_track) {
    const auto track = std::ranges::find(project.tracks, id_of_track, &Track::id);
    if (track == project.tracks.end()) throw Error(ErrorCode::missing, "Track does not exist");
    std::vector<ValueMap> rows;
    const auto add = [&](const char* connection, const char* name, std::uint64_t other) -> ValueMap& {
        return rows.emplace_back(table(field("connection", connection), field(name, id(other))));
    };
    for (const auto& relation : project.relations)
        if (relation.from == track->id || relation.to == track->id) {
            auto& row = add("relation", "track", (relation.from == track->id ? relation.to : relation.from).value);
            for (auto& item : relation_row(project, relation)) row.push_back(std::move(item));
        }
    if (track->parent.value) add("parent", "track", track->parent.value);
    for (const auto& child : project.tracks)
        if (child.parent == track->id) add("child", "track", child.id.value);
    if (!plays_into_parent(*track)) add("output", "group", track->output.value);
    for (const auto& send : track->sends) add("send", "group", send.destination.value);
    const auto effects = [&](std::uint64_t channel, const std::vector<Insert>& inserts) {
        for (const auto& insert : inserts) {
            const auto listen = [&](const char* connection, std::uint64_t source) {
                if (!source || (source != track->id.value && channel != track->id.value)) return;
                // Heard by an effect on the channel, or the source that an effect of this track hears.
                const bool heard = source == track->id.value;
                auto& row = add(connection, "channel", heard ? channel : source);
                row.emplace_back("slot", id(insert.id.value));
                row.emplace_back("direction", one(heard ? "to" : "from"));
            };
            listen("key", insert.key.channel);
            listen("notes", insert.notes.value);
        }
    };
    for (const auto& other : project.tracks) effects(other.id.value, other.inserts);
    for (const auto& group : project.groups) effects(group.id.value, group.inserts);
    effects(0, project.master_inserts);
    std::set<AudioAssetId> recordings;
    for (const auto& region : track->regions)
        if (recordings.insert(region.asset).second) add("recording", "asset", region.asset.value);
    return rows_of(std::move(rows), [](const ValueMap& row) { return row; });
}

const SavedScript& script_with(const Project& project, ScriptId wanted) {
    const auto script = std::ranges::find(project.scripts, wanted, &SavedScript::id);
    if (script == project.scripts.end()) throw Error(ErrorCode::missing, "Script does not exist");
    return *script;
}

// SCRIPT-001 S7 (ADR-132).
ValueMap script_row(const SavedScript& script) {
    const auto& made = script.results;
    return table(field("id", id(script.id.value)), field("name", script.name), field("runtime", script.runtime), field("sourceBytes", script.source.size()),
                 field("argumentBytes", script.arguments.size()), field("seed", id(script.seed)), field("first", id(made.first)), field("end", id(made.end)),
                 field("firstSource", id(made.first_source)), field("endSource", id(made.end_source)));
}

template<class Item> // A concept, because MSVC answers no to the same question inside a generic lambda.
concept Named = requires(const Item& item) { item.name; };

// What the last saved run made and still exists, without notes and automation, which belong to these.
QueryRows script_results(const Project& project, const SavedScript& script) {
    std::vector<ValueMap> rows;
    const auto add = [&](const char* kind, const auto& items, std::uint64_t first, std::uint64_t end) {
        for (const auto& item : items) {
            if (item.id.value < first || item.id.value >= end) continue;
            rows.push_back(table(field("kind", kind), field("id", id(item.id.value))));
            if constexpr (Named<std::remove_cvref_t<decltype(item)>>) rows.back().emplace_back("name", one(item.name));
        }
    };
    const auto& made = script.results;
    const auto entities = [&](const char* kind, const auto& items) { add(kind, items, made.first, made.end); };
    entities("track", project.tracks);
    entities("group", project.groups);
    for (const auto& track : project.tracks) {
        entities("clip", track.clips);
        entities("audioItem", track.regions);
        entities("insert", track.inserts);
    }
    for (const auto& group : project.groups) entities("insert", group.inserts);
    entities("insert", project.master_inserts);
    entities("pattern", project.patterns);
    entities("patternPlacement", project.pattern_placements);
    entities("marker", project.markers);
    add("source", project.sources, made.first_source, made.end_source);
    return rows_of(std::move(rows), [](const ValueMap& row) { return row; });
}

// The rows of one part, joined, are its exact text.
QueryRows script_text(const SavedScript& script) {
    constexpr std::size_t row = 512;
    std::vector<std::pair<const char*, std::string>> rows;
    for (const auto& [part, text] : {std::pair{"arguments", &script.arguments}, {"source", &script.source}})
        for (const auto piece : text_pieces(*text, row)) rows.emplace_back(part, piece);
    return rows_of(std::move(rows), [](const auto& each) { return table(field("part", each.first), field("text", each.second)); });
}

// VARIANT-001: Original is not a row here. It is on every part, with ID 0.
ValueMap placement_row(const PatternPlacement& placement) {
    return table(field("id", id(placement.id.value)), field("patternId", id(placement.pattern.value)), field("start", at(placement.start)));
}

QueryRows variants(const Project& project) {
    return rows_of(project.part_variants, [&project](const PartVariant& variant) {
        std::size_t parts = 0, playing = 0;
        for (const auto& part : project.parts) {
            playing += part.active == variant.id;
            parts += part.active == variant.id || std::ranges::find(part.versions, variant.id, &PartVersion::variant) != part.versions.end();
        }
        std::size_t sounds = 0, heard = 0;
        for (const auto& sound : project.sounds) {
            heard += sound.active == variant.id;
            sounds += sound.active == variant.id || std::ranges::find(sound.versions, variant.id, &SoundVersion::variant) != sound.versions.end();
        }
        return table(field("id", id(variant.id.value)), field("name", variant.name), field("colour", variant.colour), field("away", variant.away),
                     field("partCount", parts), field("playingPartCount", playing), field("soundCount", sounds), field("playingSoundCount", heard));
    });
}

struct NamedContent {
    VariantId variant;
    PartContent content;
    std::set<SourceId> own{}; // The sources that wait with the version. The others are sources of the project.
};
// Every version of a part, ordered by variant, with the one that plays read from its track.
std::vector<NamedContent> versions_of(const Project& project, const Part& part) {
    NamedContent playing{part.active, playing_content(project, part)};
    std::vector<NamedContent> versions;
    for (const auto& [variant, content] : part.versions) {
        auto& version = versions.emplace_back(variant, content);
        for (const auto& source : content.sources) version.own.insert(source.id);
    }
    versions.insert(std::ranges::lower_bound(versions, part.active, {}, &NamedContent::variant), std::move(playing));
    // The MIDI of every clip, wherever it is kept.
    for (auto& [variant, content, own] : versions)
        for (const auto& clip : content.clips)
            if (std::ranges::find(content.sources, clip.source, &MidiSource::id) == content.sources.end())
                content.sources.push_back(*find_source(project, clip.source));
    return versions;
}

Value variant_name(const Project& project, VariantId variant) {
    const auto found = std::ranges::find(project.part_variants, variant, &PartVariant::id);
    return {found == project.part_variants.end() ? std::string("Original") : found->name};
}

QueryRows variant_parts(const Project& project) {
    return rows_of(project.parts, [&project](const Part& part) {
        ValueList versions;
        const auto music = [&](const PartContent& content) {
            PlayedMusic played;
            collect_music(project, part.track, content, part.start, part.end(), played);
            return played;
        };
        const auto original = music(content_of(project, part, {}));
        for (const auto& [variant, content, own] : versions_of(project, part)) {
            std::size_t notes = 0, points = 0;
            for (const auto& source : content.sources) notes += source.notes.size();
            for (const auto& lane : content.automation) points += lane.points.size();
            versions.push_back({table(field("variant", id(variant.value)), field("name", variant_name(project, variant)), field("playing", variant == part.active),
                                      field("clipCount", content.clips.size()), field("noteCount", notes), field("audioItemCount", content.regions.size()),
                                      field("automationPointCount", points), field("patternCount", content.placements.size()),
                                      field("fromOriginal", in_words(music_difference(original, music(content)))))});
        }
        return table(field("id", id(part.id.value)), field("trackId", id(part.track.value)), field("start", at(part.start)), field("length", at(part.length)),
                     field("playing", id(part.active.value)), field("versions", std::move(versions)));
    });
}

// What each version of a part holds, whether it plays or not. One row for each clip, source, note, control point, audio item and
// automation point, so that a page stays small.
QueryRows variant_content(const Project& project, PartId wanted) {
    const auto part = std::ranges::find(project.parts, wanted, &Part::id);
    if (part == project.parts.end()) throw Error(ErrorCode::missing, "Part does not exist");
    std::vector<ValueMap> rows;
    for (const auto& [variant, content, own] : versions_of(project, *part)) {
        const auto add = [&](const char* kind, ValueMap fields) {
            auto& row = rows.emplace_back(table(field("variant", id(variant.value)), field("kind", kind)));
            row.insert(row.end(), std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
        };
        for (const auto& clip : content.clips) add("clip", clip_row(clip));
        for (const auto& source : content.sources) {
            const auto owner = field("sourceId", id(source.id.value));
            add("source", table(field("id", id(source.id.value)), field("name", source.name), field("length", at(source.length)),
                                field("ofProject", !own.contains(source.id))));
            for (const auto& note : source.notes) {
                auto row = note_row(note);
                row.emplace_back(owner);
                add("note", std::move(row));
            }
            for (const auto& lane : source.controls)
                for (const auto& point : lane.points)
                    add("control", table(owner, field("control", control_name(lane.control)), field("tick", at(point.at)), field("value", point.value), field("curve", point.curve)));
        }
        for (const auto& region : content.regions) add("audioItem", region_row(project, region));
        for (const auto& placement : content.placements) add("patternPlacement", placement_row(placement));
        for (const auto& lane : content.automation)
            for (const auto& point : lane.points) {
                auto row = table(field("parameter", lane.parameter), field("tick", at(point.at)), field("value", point.value), field("curve", point.curve));
                if (!lane.instrument.empty()) row.emplace_back("asleep", one(lane.instrument));
                add("automation", std::move(row));
            }
    }
    return rows_of(std::move(rows), [](const ValueMap& row) { return row; });
}

// ADR-128: every version of the sound of a channel, ordered by variant, with the one that plays read from its channel.
std::vector<std::pair<VariantId, SoundContent>> versions_of(const Project& project, const SoundPart& sound) {
    std::vector<std::pair<VariantId, SoundContent>> versions{{sound.active, sound_of(project, sound.channel)}};
    for (const auto& [variant, content] : sound.versions) versions.emplace_back(variant, *content);
    std::ranges::sort(versions, {}, [](const auto& version) { return version.first; });
    return versions;
}

const char* channel_kind(const Project& project, std::uint64_t channel) {
    if (!channel) return "master";
    return std::ranges::find(project.groups, GroupId{channel}, &Group::id) != project.groups.end() ? "group" : "track";
}

QueryRows variant_sounds(const Project& project, const DeviceCatalog& devices) {
    return rows_of(project.sounds, [&project, &devices](const SoundPart& sound) {
        const std::string kind = channel_kind(project, sound.channel);
        ValueList versions;
        for (const auto& [variant, content] : versions_of(project, sound)) {
            std::size_t points = 0;
            for (const auto& lane : content.automation) points += lane.points.size();
            auto row = table(field("variant", id(variant.value)), field("name", variant_name(project, variant)), field("playing", variant == sound.active),
                             field("gain", content.gain), field("effectCount", content.inserts.size()), field("automationPointCount", points));
            if (kind == "track") row.emplace_back("instrument", one(std::string(device_label(devices, content.instrument))));
            versions.push_back({std::move(row)});
        }
        return table(field("id", id(sound.id.value)), field("channelId", id(sound.channel)), field("channelKind", kind),
                     field("playing", id(sound.active.value)), field("versions", std::move(versions)));
    });
}

// The complete settings of each version, whether it plays or not. One row for the mixer, the instrument, each send and effect
// and each automation point.
QueryRows variant_sound_content(const Project& project, const DeviceCatalog& devices, PartId wanted) {
    const auto sound = std::ranges::find(project.sounds, wanted, &SoundPart::id);
    if (sound == project.sounds.end()) throw Error(ErrorCode::missing, "Sound does not exist");
    const bool track = std::string_view(channel_kind(project, sound->channel)) == "track";
    std::vector<ValueMap> rows;
    for (const auto& [variant, content] : versions_of(project, *sound)) {
        const auto add = [&](const char* kind, ValueMap fields) {
            auto& row = rows.emplace_back(table(field("variant", id(variant.value)), field("kind", kind)));
            row.insert(row.end(), std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
        };
        auto mixer = table(field("gain", content.gain), field("effectsBypass", content.effects_bypass));
        if (track) {
            mixer.emplace_back("pan", one(content.pan));
            mixer.emplace_back("inverted", one(content.inverted));
            mixer.emplace_back("output", id(content.output.value));
        }
        add("mixer", std::move(mixer));
        if (track) {
            const auto* provider = devices.resolve(content.instrument);
            auto row = table(field("device", device_with_audio([&](std::ostream& out) {
                write_effect_state(out, content.instrument, provider && !provider->audio_bindings.empty()); })));
            add_tags(row, content.instrument_tags, content.instrument);
            add("instrument", std::move(row));
        }
        for (const auto& send : content.sends) add("send", send_row(send));
        for (auto& insert : inserts(content.inserts, devices)) {
            auto& fields = std::get<ValueMap>(insert.data);
            for (auto& [name, value] : fields) if (name == "kind") name = "effectKind";
            add("insert", std::move(fields));
        }
        for (const auto& lane : content.automation)
            for (const auto& point : lane.points)
                add("automation", table(field("slotId", id(lane.slot.value)), field("parameter", lane.parameter), field("tick", at(point.at)),
                                        field("value", point.value), field("curve", point.curve)));
    }
    return rows_of(std::move(rows), [](const ValueMap& row) { return row; });
}

// The settings of the sound that plays that differ in each version that waits, by the names that variants.send-settings takes.
QueryRows variant_sound_differences(const Project& project, const DeviceCatalog& devices, PartId wanted) {
    const auto sound = std::ranges::find(project.sounds, wanted, &SoundPart::id);
    if (sound == project.sounds.end()) throw Error(ErrorCode::missing, "Sound does not exist");
    const auto now = sound_of(project, sound->channel);
    const auto shown = [](const SettingValue& value) { return std::visit([](const auto& item) { return Value{item}; }, value); };
    std::vector<ValueMap> rows;
    for (const auto& [variant, content] : sound->versions)
        for (const auto& [setting, here, there] : sound_differences(now, *content, devices))
            rows.push_back(table(field("variant", id(variant.value)), field("setting", setting), field("here", shown(here)), field("there", shown(there))));
    return rows_of(std::move(rows), [](const ValueMap& row) { return row; });
}

std::string find_text(const ValueMap& fields, std::string_view name) {
    const auto* value = find_value(fields, name);
    if (const auto* text = std::get_if<std::string>(&value->data)) return *text;
    reject_field(name, "text", shown(*value));
}

} // namespace

Value item_instrument_value(const Project& project, const DeviceCatalog& devices, const ItemInstrumentRequest& request) {
    return {item_instrument_row(devices, request, plan_item_instrument(project, devices, request))};
}

std::span<const ProjectQuery> project_queries() { return queries; }

QueryRows project_rows(std::string_view kind, const Project& project, const DeviceCatalog& devices, std::uint64_t parent,
                       std::optional<std::uint64_t> channel, std::string_view filter) {
    if (kind == "tracks")
        return rows_of(project.tracks, [](const Track& track) { return table(field("id", id(track.id.value)), field("name", track.name)); });
    if (kind == "clips" || kind == "ordinary_clips") {
        if (kind == "clips" && !project.pattern_placements.empty())
            throw Error(ErrorCode::version, "This arrangement requires pattern-placements.list and clips.list-ordinary");
        const auto track = std::ranges::find(project.tracks, TrackId{parent}, &Track::id);
        if (track == project.tracks.end()) throw Error(ErrorCode::missing, "Track does not exist");
        return rows_of(track->clips, clip_row);
    }
    if (kind == "notes" || kind == "source_notes") {
        const auto* source = kind == "notes" ? nullptr : find_source(project, SourceId{parent});
        if (kind == "notes")
            for (const auto& track : project.tracks)
                if (const auto clip = std::ranges::find(track.clips, ClipId{parent}, &MidiClip::id); clip != track.clips.end()) source = find_source(project, clip->source);
        if (!source) throw Error(ErrorCode::missing, "Clip or MIDI source does not exist");
        return rows_of(source->notes, note_row);
    }
    if (kind == "sources") return sources(project);
    if (kind == "source_controls") {
        // One row per point, so a page stays small however long a lane is.
        const auto* source = find_source(project, SourceId{parent});
        if (!source) throw Error(ErrorCode::missing, "MIDI source does not exist");
        std::vector<std::pair<unsigned, AutomationPoint>> points;
        for (const auto& lane : source->controls)
            for (const auto& point : lane.points) points.emplace_back(lane.control, point);
        return rows_of(std::move(points), [](const auto& row) {
            return table(field("control", control_name(row.first)), field("tick", at(row.second.at)), field("value", row.second.value),
                         field("curve", row.second.curve));
        });
    }
    if (kind == "tempos")
        return rows_of(project.tempos, [](const TempoPoint& point) {
            return table(field("id", id(point.id.value)), field("start", at(point.start)), field("milliBpm", point.milli_bpm), field("ramp", point.ramp));
        });
    if (kind == "meters")
        return rows_of(project.meters, [](const MeterPoint& point) {
            return table(field("id", id(point.id.value)), field("start", at(point.start)), field("numerator", point.meter.numerator),
                         field("denominator", point.meter.denominator));
        });
    if (kind == "markers")
        return rows_of(project.markers, [](const Marker& marker) {
            return table(field("id", id(marker.id.value)), field("name", marker.name), field("start", at(marker.start)), field("length", at(marker.length)));
        });
    if (kind == "relations") return rows_of(project.relations, [&project](const Relation& relation) { return relation_row(project, relation); });
    if (kind == "connections") return connections(project, TrackId{parent});
    if (kind == "scripts") return rows_of(project.scripts, script_row);
    if (kind == "script_text") return script_text(script_with(project, ScriptId{parent}));
    if (kind == "script_results") return script_results(project, script_with(project, ScriptId{parent}));
    if (kind == "variants") return variants(project);
    if (kind == "variant_parts") return variant_parts(project);
    if (kind == "variant_content") return variant_content(project, PartId{parent});
    if (kind == "variant_sounds") return variant_sounds(project, devices);
    if (kind == "variant_sound_content") return variant_sound_content(project, devices, PartId{parent});
    if (kind == "variant_sound_differences") return variant_sound_differences(project, devices, PartId{parent});
    if (kind == "production" || kind == "devices" || kind == "resources")
        return track_devices(project, devices, kind == "production", kind == "resources");
    if (kind == "assets")
        return rows_of(project.assets, [&project](const AudioAsset& asset) {
            auto row = written([&](std::ostream& out) { write_audio_asset(out, asset); });
            restore_id(*member(row, "id"));
            // ADR-134: the versions of the song that this asset keeps the sound of.
            ValueList kept;
            for (const auto& each : project.kept_audio)
                if (each.asset == asset.id) kept.push_back({table(field("variant", id(each.variant.value)), field("time", each.time))});
            auto fields = std::get<ValueMap>(std::move(row.data));
            fields.emplace_back("kept", Value{std::move(kept)});
            return fields;
        });
    if (kind == "instruments") return instruments(project, devices);
    if (kind == "routing") return routing(project, devices);
    if (kind == "inserts") return insert_places(project, devices, channel, filter);
    if (kind == "patterns")
        return rows_of(project.patterns, [](const Pattern& pattern) {
            return table(field("id", id(pattern.id.value)), field("name", pattern.name), field("length", at(pattern.length)), field("laneCount", pattern.lanes.size()));
        });
    if (kind == "pattern_lanes") {
        const auto* pattern = find_pattern(project, PatternId{parent});
        if (!pattern) throw Error(ErrorCode::missing, "Pattern does not exist");
        return rows_of(pattern->lanes, [](const PatternLane& lane) {
            return table(field("id", id(lane.id.value)), field("name", lane.name), field("trackId", id(lane.track.value)), field("sourceId", id(lane.source.value)));
        });
    }
    if (kind == "pattern_placements")
        return rows_of(project.pattern_placements, placement_row);
    if (kind == "automation") return automation(project, devices, channel);
    throw Error(ErrorCode::format, "This query is not a list of project rows");
}

ValueMap timing_position(const Project& project, Tick tick, unsigned sample_rate) {
    if (tick.value < 0 || tick.value > max_tick) throw Error(ErrorCode::invalid, "Position tick out of range");
    const TempoIndex index(project.tempos, sample_rate);
    const auto position = MeterIndex(project.meters).position(tick);
    return table(field("tick", at(tick)), field("milliBpm", index.tempo_at(tick)),
                 field("elapsedMillis", id(TempoIndex::milliseconds(project.tempos).frame(tick).value)), field("sampleRateHz", sample_rate),
                 field("sampleFrame", id(index.frame(tick).value)),
                 field("musicalPosition", table(field("bar", position.bar), field("beat", position.beat), field("beatTick", position.beat_tick),
                                                field("barStart", at(position.bar_start)), field("barEnd", at(position.bar_end)),
                                                field("numerator", position.meter.numerator), field("denominator", position.meter.denominator))));
}

Value read_project(std::string_view kind, const Project& project, const DeviceCatalog& devices, const ValueMap& given,
                   const std::function<void(const DeviceOperation&)>& admit) {
    const auto query = std::ranges::find(queries, kind, &ProjectQuery::kind);
    if (query == queries.end()) throw Error(ErrorCode::format, "Unknown query", {0, std::string(kind), {}, {}, {}});
    auto fields = given;
    const auto first = query->fields.substr(0, query->fields.find(':'));
    const bool owned = first == "track" || first == "clip" || first == "source" || first == "pattern" || first == "part" || first == "sound" || first == "script";
    if (owned && !find_value(fields, first))
        for (auto& field : fields) if (field.first == "parent") field.first = first;
    try {
        only_known(query->fields, fields);
        Input input(query->fields, fields);
        const auto has = [&](std::string_view name) { return find_value(fields, name) != nullptr; };
        if (kind == "timing") {
            const Tick tick{input.integer<std::int64_t>()};
            return {timing_position(project, tick, has("sample_rate_hz") ? input.integer<unsigned>() : 48'000)};
        }
        if (kind == "instrument_from_item") {
            ItemInstrumentRequest request{{input.integer<std::uint64_t>()}, input.word()};
            request.offset = input.integer_or<std::uint64_t>(0);
            request.frames = input.integer_or<std::uint64_t>(0);
            request.slices = input.flag_or(false);
            return item_instrument_value(project, devices, request);
        }
        if (kind == "notes_outside_key") {
            const TrackId track{input.integer<std::uint64_t>()};
            const auto key = input.name();
            const auto scale = input.name();
            const auto offset = input.integer_or<std::size_t>(0);
            const auto limit = input.integer_or<std::size_t>(device_page_limit);
            return written([&](std::ostream& out) { write_notes_outside_key(out, project, devices, track, key, scale, offset, limit); });
        }
        if (kind == "notes_key") {
            const auto section = input.given() ? input.name() : std::string{};
            const bool has_start = input.given();
            Tick start{};
            if (has_start) start = Tick{input.integer<std::int64_t>()};
            const bool has_end = input.given();
            Tick end{};
            if (has_end) end = Tick{input.integer<std::int64_t>()};
            if (has_start != has_end)
                throw Error(ErrorCode::invalid, "Provide both start and end ticks for an explicit range");
            const std::optional<NotesTickRange> range = has_start ? std::optional{NotesTickRange{start, end}} : std::nullopt;
            std::vector<TrackId> tracks;
            if (input.given()) {
                const auto list_text = input.word();
                std::size_t pos = 0;
                while (pos < list_text.size()) {
                    const auto comma = list_text.find(',', pos);
                    const auto token = list_text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    if (token.empty()) throw Error(ErrorCode::format, "Tracks must be comma-separated track IDs");
                    std::uint64_t tid{};
                    const auto parsed = std::from_chars(token.data(), token.data() + token.size(), tid);
                    if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || tid == 0)
                        throw Error(ErrorCode::format, "Tracks must be comma-separated track IDs");
                    tracks.push_back(TrackId{tid});
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
            }
            return written([&](std::ostream& out) { write_notes_key(out, project, devices, range, section, tracks); });
        }
        if (kind == "device_type") {
            const auto type = input.word();
            const auto filter = has("filter") ? input.word() : std::string{};
            const bool kernel = !devices.find(type) && !devices.processor_effect(type);
            if (kernel) {
                auto reply = written([&](std::ostream& out) { write_device_description(out, devices, type, 0, device_page_limit, filter); });
                return std::move(*member(reply, "device"));
            }
            return every_page("device", "parameters", [&](std::ostream& out, std::size_t offset) {
                write_device_description(out, devices, type, offset, device_page_limit, filter);
            });
        }
        if (kind.starts_with("device_")) {
            const auto channel = input.integer<std::uint64_t>(), slot = input.integer<std::uint64_t>();
            if (kind == "device_operation") {
                const auto operation = input.word();
                const auto arguments = operation_arguments(input);
                auto reply = written([&](std::ostream& out) { write_device_query(out, project, devices, channel, slot, operation, arguments, admit); });
                return std::move(*member(reply, "results"));
            }
            const auto device = find_device(project, devices, channel, slot);
            if (device.provider->create_inspector) throw Error(ErrorCode::missing, "Only the open plug-in can tell what it shows");
            if (kind == "device_values") {
                const auto filter = has("filter") ? input.word() : std::string{};
                return every_page(nullptr, "items", [&](std::ostream& out, std::size_t offset) { write_device_values(out, device, {}, offset, device_page_limit, filter); });
            }
            const auto parameter = device_parameter_index(*device.provider, input.word());
            const auto text = input.word();
            return written([&](std::ostream& out) { write_device_match(out, device, parameter, text); });
        }
        const auto parent = owned ? input.integer<std::uint64_t>() : 0;
        const auto channel = has("channel") ? std::optional(input.integer<std::uint64_t>()) : std::nullopt;
        const auto filter = has("filter") ? find_text(fields, "filter") : std::string{};
        const auto rows = project_rows(kind, project, devices, parent, channel, filter);
        ValueList list;
        list.reserve(rows.count);
        for (std::size_t i = 0; i < rows.count; ++i) list.push_back(rows.row(i));
        return {std::move(list)};
    } catch (const Error& error) {
        auto where = error.fault.value_or(CommandFault{});
        where.operation = std::string(kind);
        throw Error(error.code, error.what(), std::move(where));
    }
}

Value read_json(std::string_view text) { return value_of(parse_json(text)); }

void write_client_json(std::ostream& out, const Value& value) {
    struct Writer {
        std::ostream& out;
        void operator()(std::monostate) const { out << "null"; }
        void operator()(bool item) const { out << (item ? "true" : "false"); }
        void operator()(std::int64_t item) const { out << std::to_string(item); }
        void operator()(std::uint64_t item) const { out << '"' << std::to_string(item) << '"'; }
        void operator()(double item) const {
            std::array<char, 32> digits{};
            out.write(digits.data(), std::to_chars(digits.data(), digits.data() + digits.size(), item).ptr - digits.data());
        }
        void operator()(const std::string& item) const { out << json_quote(item); }
        void operator()(const ValueList& items) const {
            out << '[';
            for (const auto& item : items) {
                if (&item != items.data()) out << ',';
                std::visit(*this, item.data);
            }
            out << ']';
        }
        void operator()(const ValueMap& fields) const {
            out << '{';
            for (const auto& item : fields) {
                if (&item != fields.data()) out << ',';
                out << json_quote(item.first) << ':';
                std::visit(*this, item.second.data);
            }
            out << '}';
        }
    };
    std::visit(Writer{out}, value.data);
}

} // namespace kj
