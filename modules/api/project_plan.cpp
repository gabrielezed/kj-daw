#include <kj/project_plan.hpp>

#include "json.hpp"

#include <kj/api.hpp>
#include <kj/records.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <charconv>
#include <initializer_list>
#include <ostream>
#include <set>
#include <optional>
#include <sstream>
#include <utility>

namespace kj {
namespace {

using Kind = Json::Kind;

// Leaves room in a record for the operation, its target and the parameter name.
constexpr std::size_t points_per_record_bytes = max_record_bytes - 224;

// A field of an operation, as JSON for clients and as text for the KJ-EDIT record.
struct Field { std::string name, json, record; };

Field entity_field(std::string name, std::uint64_t id) {
    return {std::move(name), '"' + std::to_string(id) + '"', std::to_string(id)};
}
Field number_field(std::string name, std::int64_t value) { return {std::move(name), std::to_string(value), std::to_string(value)}; }
Field text_field(std::string name, std::string_view value) {
    std::string quoted = "\"";
    for (const auto c : value) {
        if (c == '"' || c == '\\') quoted += '\\';
        quoted += c;
    }
    return {std::move(name), json_quote(value), quoted + '"'};
}

[[noreturn]] void fail(const std::string& path, const std::string& reason, ErrorCode code = ErrorCode::invalid) {
    throw Error(code, (path.empty() ? "document" : path) + ": " + reason);
}

// Runs an action whose errors lack the place in the document.
template<class Action> auto located(const std::string& path, Action&& action) {
    try {
        return action();
    } catch (const Error& error) {
        fail(path, error.what(), error.code);
    }
}

void check_fields(const Json& value, const std::string& path, std::initializer_list<std::string_view> known) {
    if (value.kind != Kind::object) fail(path, "Expected an object", ErrorCode::format);
    for (const auto& [name, content] : value.members) {
        if (std::ranges::find(known, name) != known.end()) continue;
        std::string expected;
        for (const auto field : known) expected += (expected.empty() ? "" : ", ") + std::string(field);
        fail(path, "Unknown field " + json_quote(name) + ", expected " + expected, ErrorCode::format);
    }
}

std::string member(const std::string& path, std::string_view name) { return path.empty() ? std::string(name) : path + '.' + std::string(name); }

std::int64_t integer(const Json& value, const std::string& path) {
    std::int64_t number{};
    const auto& text = value.text;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), number);
    if (value.kind != Kind::number || result.ec != std::errc{} || result.ptr != text.data() + text.size())
        fail(path, "Expected an integer", ErrorCode::format);
    return number;
}

bool boolean(const Json& value, const std::string& path) {
    if (value.kind != Kind::boolean) fail(path, "Expected true or false", ErrorCode::format);
    return value.flag;
}

const std::string& string(const Json& value, const std::string& path) {
    if (value.kind != Kind::string) fail(path, "Expected a string", ErrorCode::format);
    return value.text;
}

bool same_letters(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

// The value a document gives a parameter, in the type its descriptor declares.
ParameterValue parameter_value(const ParameterDescriptor& descriptor, const Json& value, const std::string& path) {
    if (descriptor.kind == ParameterKind::boolean) return boolean(value, path);
    if (value.kind == Kind::string) {
        for (const auto& choice : descriptor.choices)
            if (same_letters(choice.label, value.text)) return choice.value;
        if (const auto quantity = decode_quantity(value.text); quantity && descriptor.kind != ParameterKind::choice)
            return located(path, [&] { return resolve_quantity(descriptor, *quantity); });
        fail(path, descriptor.kind == ParameterKind::choice ? "Unknown choice" : "Expected a number, or a number with its unit");
    }
    if (value.kind != Kind::number) fail(path, "Expected a number", ErrorCode::format);
    if (descriptor.kind == ParameterKind::continuous) {
        double number{};
        const auto result = std::from_chars(value.text.data(), value.text.data() + value.text.size(), number);
        if (result.ec != std::errc{}) fail(path, "The number is out of range");
        return number;
    }
    const auto number = integer(value, path);
    if (number < INT32_MIN || number > INT32_MAX) fail(path, "The number is out of range");
    return static_cast<std::int32_t>(number);
}

struct Entry {
    const Json* json{};
    std::string path;
    std::uint64_t id{};

    const Json* find(std::string_view name) const { return json->find(name); }
    bool flagged(std::string_view name) const {
        const auto* value = find(name);
        return value && boolean(*value, member(path, name));
    }
};

class Builder {
public:
    Builder(const Project& project, const DeviceCatalog& devices)
        : devices_(devices), scratch_(upgraded(project, devices), devices) {}

    ProjectPlan run(const Json& document) && {
        check_fields(document, "", {"groups", "tracks", "master"});
        auto groups = entries(document, "", "groups"), tracks = entries(document, "", "tracks");
        for (const auto& group : groups)
            check_fields(*group.json, group.path, {"as", "id", "name", "gain", "effectsBypass", "inserts", "automation", "remove"});
        for (const auto& track : tracks)
            check_fields(*track.json, track.path, {"as", "id", "name", "role", "recording", "midiInput", "midiName", "midiChannel", "midiOutput", "midiOutputName", "midiOutputChannel", "bankMsb", "bankLsb", "program", "parent", "gain", "pan", "mute", "solo", "inverted", "output", "send", "sends",
                                                   "instrument", "effectsBypass", "inserts", "automation", "remove"});
        // Names and existing entities first, so that entries may refer to each other in any order.
        for (auto& group : groups) find_channel(group, true);
        for (auto& track : tracks) find_channel(track, false);
        for (auto& group : groups) {
            if (group.id || group.flagged("remove")) continue;
            create(group, "groups.add", {text_field("name", string(*group.find("name"), group.path))});
        }
        create_tracks(tracks);
        for (const auto& group : groups) if (!group.flagged("remove")) set_group(group);
        for (const auto& track : tracks) if (!track.flagged("remove")) set_track(track);

        const auto* master = document.find("master");
        const Entry bus{master, "master", 0};
        if (master) {
            check_fields(*master, bus.path, {"gain", "effectsBypass", "inserts", "automation"});
            if (const auto* gain = bus.find("gain"))
                step(bus.path, "master.set-gain", {number_field("gain", integer(*gain, member(bus.path, "gain")))});
        }
        // Every insert exists before a lane or a key refers to it by name.
        std::vector<Entry> channels;
        if (master) channels.push_back(bus);
        for (const auto* list : {&groups, &tracks})
            for (const auto& entry : *list) if (!entry.flagged("remove")) channels.push_back(entry);
        for (const auto& channel : channels) {
            set_inserts(channel);
            if (const auto* bypass = channel.find("effectsBypass"))
                step(channel.path, "inserts.bypass-all", {entity_field("channel", channel.id),
                     number_field("bypass", boolean(*bypass, member(channel.path, "effectsBypass")))});
        }
        for (const auto& channel : channels) set_automation(channel);
        // Removals come last, when nothing in the document still points at what goes.
        for (const auto& track : tracks)
            if (track.id && track.flagged("remove")) step(track.path, "tracks.remove", {entity_field("track", track.id)});
        for (const auto& group : groups)
            if (group.id && group.flagged("remove")) step(group.path, "groups.remove", {entity_field("group", group.id)});
        list_untouched();
        return std::move(plan_);
    }

private:
    static Project upgraded(Project project, const DeviceCatalog& devices) {
        upgrade_effects(project, devices);
        return project;
    }

    const Project& project() const { return *scratch_.snapshot().project; }

    static std::vector<Entry> entries(const Json& owner, const std::string& path, std::string_view name) {
        std::vector<Entry> result;
        const auto* list = owner.find(name);
        if (!list) return result;
        const auto place = member(path, name);
        if (list->kind != Kind::array) fail(place, "Expected an array", ErrorCode::format);
        for (std::size_t i = 0; i < list->items.size(); ++i) {
            result.push_back({&list->items[i], place + '[' + std::to_string(i) + ']', 0});
            if (list->items[i].kind != Kind::object) fail(result.back().path, "Expected an object", ErrorCode::format);
        }
        return result;
    }

    // Applies operations to the scratch project as one edit and keeps them only when they change it.
    std::optional<EditResult> steps(const std::string& path, std::vector<std::pair<std::string, std::vector<Field>>> operations) {
        if (operations.empty()) return std::nullopt;
        std::vector<CombineStep> made;
        std::string batch = "KJ-EDIT 1\n";
        for (auto& [operation, fields] : operations) {
            CombineStep one{operation, {}, operation, path};
            for (auto& field : fields) {
                one.record += ' ' + field.record;
                one.fields.push_back({std::move(field.name), std::move(field.json)});
            }
            batch += one.record + '\n';
            made.push_back(std::move(one));
        }
        return located(path, [&]() -> std::optional<EditResult> {
            std::istringstream input(batch);
            const auto commands = read_batch(input);
            const auto before = scratch_.snapshot().revision;
            auto result = scratch_.commit(before, commands);
            if (result.state.revision == before) return std::nullopt;
            std::ranges::move(made, std::back_inserter(plan_.steps));
            return result;
        });
    }
    std::optional<EditResult> step(const std::string& path, std::string operation, std::vector<Field> fields) {
        std::vector<std::pair<std::string, std::vector<Field>>> one;
        one.emplace_back(std::move(operation), std::move(fields));
        return steps(path, std::move(one));
    }

    void name(const Entry& entry) {
        const auto* as = entry.find("as");
        if (!as) return;
        const auto path = member(entry.path, "as");
        const auto& alias = string(*as, path);
        if (!valid_batch_name(alias)) fail(path, "A name is $ and up to 32 letters, digits, - or _");
        if (!plan_.names.emplace(alias, entry.id).second) fail(path, "The name is already used");
    }

    // "4" is an ID, "$bus" a name of this document and any other text the name of an entity.
    static bool is_id(std::string_view text) {
        return !text.empty() && std::ranges::all_of(text, [](unsigned char c) { return std::isdigit(c) != 0; });
    }
    static std::uint64_t parse_id(const std::string& text, const std::string& path) {
        std::uint64_t id{};
        const auto result = std::from_chars(text.data(), text.data() + text.size(), id);
        if (!is_id(text) || result.ec != std::errc{} || !id) fail(path, "Expected an ID as a string, such as \"4\"", ErrorCode::format);
        return id;
    }
    template<class Items> static std::uint64_t by_name(const Items& items, const std::string& text, const std::string& path) {
        std::uint64_t found{};
        for (const auto& item : items) {
            if (item.name != text) continue;
            if (found) fail(path, "Several entities are named " + json_quote(text) + ". Use the ID");
            found = item.id.value;
        }
        return found;
    }
    template<class Items> static bool holds(const Items& items, std::uint64_t id) {
        return std::ranges::any_of(items, [&](const auto& item) { return item.id.value == id; });
    }

    void find_channel(Entry& entry, bool group) {
        const auto *id = entry.find("id"), *label = entry.find("name");
        if (!id && !label) fail(entry.path, "Give a name or an id");
        const auto existing = [&](std::uint64_t value) { return group ? holds(project().groups, value) : holds(project().tracks, value); };
        const auto removing = entry.flagged("remove");
        if (id) {
            const auto place = member(entry.path, "id");
            entry.id = parse_id(string(*id, place), place);
            if (!existing(entry.id)) {
                if (!removing) fail(place, "Unknown ID", ErrorCode::missing);
                entry.id = 0;
            }
        } else {
            const auto place = member(entry.path, "name");
            const auto& text = string(*label, place);
            entry.id = group ? by_name(project().groups, text, place) : by_name(project().tracks, text, place);
            if (!entry.id && !removing && !pending_.emplace(group, text).second) fail(place, "Two entries describe the same name");
        }
        if (entry.id && !channels_.insert(entry.id).second) fail(entry.path, "Two entries describe the same entity");
        if (!removing) name(entry);
        else if (entry.find("as")) fail(member(entry.path, "as"), "An entry that is removed has no name");
    }

    void create(Entry& entry, const std::string& operation, std::vector<Field> fields) {
        const auto result = step(entry.path, operation, std::move(fields));
        entry.id = result->created.front();
        channels_.insert(entry.id);
        if (const auto* as = entry.find("as")) plan_.names[as->text] = entry.id;
    }

    // The ID a reference stands for, or zero while the entity it names is still to be created.
    template<class Items> std::uint64_t refer(const Json& value, const std::string& path, const Items& items, bool required = true) const {
        const auto& text = string(value, path);
        std::uint64_t id{};
        if (text.starts_with('$')) {
            const auto found = plan_.names.find(text);
            if (found == plan_.names.end()) fail(path, "Unknown name " + text, ErrorCode::missing);
            id = found->second;
            if (id && !holds(items, id)) fail(path, text + " names another kind of entity");
        } else {
            id = is_id(text) ? parse_id(text, path) : by_name(items, text, path);
            if (id && !holds(items, id)) fail(path, "Unknown ID", ErrorCode::missing);
        }
        if (!id && required) fail(path, "Nothing is named " + json_quote(text), ErrorCode::missing);
        return id;
    }

    // Parents before their children, otherwise in the order of the document.
    void create_tracks(std::vector<Entry>& tracks) {
        for (bool progress = true; progress;) {
            progress = false;
            for (auto& track : tracks) {
                if (track.id || track.flagged("remove")) continue;
                const auto text = text_field("name", string(*track.find("name"), track.path));
                const auto* parent = track.find("parent");
                if (!parent || parent->kind == Kind::null) {
                    create(track, "tracks.add", {text});
                } else {
                    const auto owner = refer(*parent, member(track.path, "parent"), project().tracks, false);
                    if (!owner) continue;
                    create(track, "tracks.add-child", {entity_field("parent", owner), text});
                }
                progress = true;
            }
        }
        for (const auto& track : tracks)
            if (!track.id && !track.flagged("remove"))
                fail(member(track.path, "parent"), "The parent track does not exist", ErrorCode::missing);
    }

    void set_group(const Entry& group) {
        const auto& current = *std::ranges::find(project().groups, GroupId{group.id}, &Group::id);
        if (const auto* label = group.find("name"); label && string(*label, member(group.path, "name")) != current.name)
            fail(member(group.path, "name"), "A group cannot be renamed");
        if (const auto* gain = group.find("gain"))
            step(group.path, "groups.set-gain", {entity_field("group", group.id), number_field("gain", integer(*gain, member(group.path, "gain")))});
    }

    void set_track(const Entry& track) {
        const auto target = entity_field("track", track.id);
        const auto place = [&](std::string_view name) { return member(track.path, name); };
        if (const auto* label = track.find("name")) step(track.path, "tracks.rename", {target, text_field("name", string(*label, place("name")))});
        if (track.find("midiOutput") || track.find("midiOutputName") || track.find("midiOutputChannel") || track.find("bankMsb") || track.find("bankLsb") || track.find("program")) {
            const auto& route = std::ranges::find(project().tracks, TrackId{track.id}, &Track::id)->midi_output;
            step(track.path, "tracks.set-midi-output", {target,
                text_field("midiOutput", track.find("midiOutput") ? string(*track.find("midiOutput"), place("midiOutput")) : route.device),
                text_field("midiOutputName", track.find("midiOutputName") ? string(*track.find("midiOutputName"), place("midiOutputName")) : route.name),
                number_field("midiOutputChannel", track.find("midiOutputChannel") ? integer(*track.find("midiOutputChannel"), place("midiOutputChannel")) : route.channel),
                number_field("bankMsb", track.find("bankMsb") ? integer(*track.find("bankMsb"), place("bankMsb")) : route.msb),
                number_field("bankLsb", track.find("bankLsb") ? integer(*track.find("bankLsb"), place("bankLsb")) : route.lsb),
                number_field("program", track.find("program") ? integer(*track.find("program"), place("program")) : route.program)});
        }
        const auto* port = track.find("midiInput");
        const auto* saved = track.find("midiName");
        const auto* channel = track.find("midiChannel");
        if (port || saved || channel) {
            const auto& route = std::ranges::find(project().tracks, TrackId{track.id}, &Track::id)->midi;
            step(track.path, "tracks.set-midi-input", {target,
                text_field("midiInput", port ? string(*port, place("midiInput")) : route.input),
                text_field("midiName", saved ? string(*saved, place("midiName")) : route.name),
                number_field("midiChannel", channel ? integer(*channel, place("midiChannel")) : route.channel)});
        }
        if (const auto* role = track.find("role")) step(track.path, "tracks.set-role", {target, text_field("role", string(*role, place("role")))});
        if (const auto* recording = track.find("recording")) {
            const auto path = place("recording");
            check_fields(*recording, path, {"input", "channels", "armed", "monitor"});
            // A part that is left out keeps its value. Without an input nothing else is left to keep.
            const auto found = std::ranges::find(project().tracks, TrackId{track.id}, &Track::id);
            auto next = found == project().tracks.end() ? TrackInput{} : found->input;
            const auto read = [&](std::string_view name) { return member(path, name); };
            std::int64_t input = next.first;
            if (const auto* value = recording->find("input")) input = integer(*value, read("input"));
            if (!input) next = {};
            std::int64_t channels = next.channels;
            if (const auto* value = recording->find("channels")) channels = integer(*value, read("channels"));
            if (const auto* value = recording->find("armed")) next.armed = boolean(*value, read("armed"));
            if (const auto* value = recording->find("monitor")) next.monitor = boolean(*value, read("monitor"));
            step(track.path, "tracks.set-input", {target, number_field("input", input), number_field("channels", channels),
                                                  number_field("armed", next.armed), number_field("monitor", next.monitor)});
        }
        if (const auto* parent = track.find("parent"))
            step(track.path, "tracks.set-parent", {target, entity_field("parent", parent->kind == Kind::null ? 0 :
                refer(*parent, place("parent"), project().tracks))});
        if (const auto* gain = track.find("gain")) step(track.path, "tracks.set-gain", {target, number_field("gain", integer(*gain, place("gain")))});
        if (const auto* pan = track.find("pan")) step(track.path, "tracks.set-pan", {target, number_field("pan", integer(*pan, place("pan")))});
        if (const auto* mute = track.find("mute")) step(track.path, "tracks.set-mute", {target, number_field("mute", boolean(*mute, place("mute")))});
        if (const auto* inverted = track.find("inverted"))
            step(track.path, "tracks.set-polarity", {target, number_field("inverted", boolean(*inverted, place("inverted")))});
        if (const auto* solo = track.find("solo")) step(track.path, "tracks.set-solo", {target, number_field("solo", boolean(*solo, place("solo")))});
        if (const auto* output = track.find("output"))
            step(track.path, "routing.output", {target, entity_field("destination", output->kind == Kind::null ? 0 :
                output_of(track, *output, place("output")))});
        if (const auto* send = track.find("send")) set_send(track, *send, target);
        if (track.find("sends")) set_sends(track, target);
        if (const auto* instrument = track.find("instrument")) set_instrument(track, *instrument, target);
    }

    // A group, or the parent that the track already has (ADR-091).
    std::uint64_t output_of(const Entry& track, const Json& output, const std::string& path) {
        const auto& tracks = project().tracks;
        const auto parent = std::ranges::find(tracks, std::ranges::find(tracks, TrackId{track.id}, &Track::id)->parent, &Track::id);
        if (parent != tracks.end()) {
            const auto& text = string(output, path);
            const auto named = plan_.names.find(text);
            if (text == std::to_string(parent->id.value) || (named != plan_.names.end() && named->second == parent->id.value)) return parent->id.value;
            // A group with the same name keeps the meaning that the name always had.
            if (text == parent->name && std::ranges::find(project().groups, text, &Group::name) == project().groups.end()) return parent->id.value;
        }
        return refer(output, path, project().groups);
    }

    void set_send(const Entry& track, const Json& send, const Field& target) {
        const auto path = member(track.path, "send");
        if (send.kind == Kind::null) {
            step(path, "routing.send", {target, entity_field("destination", 0), number_field("gain", 0)});
            return;
        }
        check_fields(send, path, {"to", "gain"});
        const auto* to = send.find("to");
        if (!to) fail(path, "Give the group in \"to\"");
        const auto destination = refer(*to, member(path, "to"), project().groups);
        const auto& current = *std::ranges::find(project().tracks, TrackId{track.id}, &Track::id);
        const auto* gain = send.find("gain");
        const auto level = gain ? integer(*gain, member(path, "gain")) : level_of(find_send(current, GroupId{destination}));
        step(path, "routing.send", {target, entity_field("destination", destination), number_field("gain", level)});
    }

    static int level_of(const Send* send) { return send ? send->gain : 0; }

    // ADR-076: sends match by their group. Those not listed stay.
    void set_sends(const Entry& track, const Field& target) {
        if (track.find("send")) fail(member(track.path, "send"), "Give either \"send\" or \"sends\"");
        const auto listed = entries(*track.json, track.path, "sends");
        const auto current = [&](std::uint64_t destination) {
            return find_send(*std::ranges::find(project().tracks, TrackId{track.id}, &Track::id), GroupId{destination});
        };
        std::set<std::uint64_t> seen;
        std::vector<std::uint64_t> destinations;
        for (const auto& send : listed) {
            check_fields(*send.json, send.path, {"to", "gain", "pre", "enabled", "remove"});
            const auto* to = send.find("to");
            if (!to) fail(send.path, "Give the group in \"to\"");
            destinations.push_back(refer(*to, member(send.path, "to"), project().groups));
            if (!seen.insert(destinations.back()).second) fail(member(send.path, "to"), "Two sends describe the same group");
        }
        // Removals first, so that a full track can swap one send for another.
        for (std::size_t i = 0; i < listed.size(); ++i)
            if (const auto* send = current(destinations[i]); send && listed[i].flagged("remove"))
                step(listed[i].path, "routing.remove-send", {entity_field("send", send->id.value)});
        for (std::size_t i = 0; i < listed.size(); ++i) {
            const auto& entry = listed[i];
            if (entry.flagged("remove")) continue;
            const auto *gain = entry.find("gain"), *pre = entry.find("pre"), *enabled = entry.find("enabled");
            const auto level = gain ? integer(*gain, member(entry.path, "gain")) : 0;
            const auto tap = pre && boolean(*pre, member(entry.path, "pre"));
            if (!current(destinations[i])) {
                step(entry.path, "routing.add-send", {target, entity_field("destination", destinations[i]),
                                                      number_field("gain", level), number_field("pre", tap)});
            } else {
                const auto id = entity_field("send", current(destinations[i])->id.value);
                if (gain) step(entry.path, "routing.set-send-gain", {id, number_field("gain", level)});
                if (pre) step(entry.path, "routing.set-send-pre", {id, number_field("pre", tap)});
            }
            if (enabled)
                step(entry.path, "routing.set-send-enabled", {entity_field("send", current(destinations[i])->id.value),
                                                              number_field("enabled", boolean(*enabled, member(entry.path, "enabled")))});
        }
    }

    const DeviceState& instrument_of(std::uint64_t track) const {
        return std::ranges::find(project().tracks, TrackId{track}, &Track::id)->instrument;
    }

    void set_instrument(const Entry& track, const Json& instrument, const Field& target) {
        const auto path = member(track.path, "instrument");
        if (instrument.kind == Kind::null) {
            if (!audio_only(instrument_of(track.id))) step(path, "devices.remove-instrument", {target});
            return;
        }
        check_fields(instrument, path, {"type", "audio", "parameters", "label"});
        if (const auto* type = instrument.find("type")) {
            const auto wanted = string(*type, member(path, "type"));
            const auto& current = instrument_of(track.id);
            // An empty stored type stands for the default instrument.
            if ((current.type.empty() ? devices_.default_type() : std::string_view(current.type)) != wanted)
                step(path, "devices.assign-instrument", {target, text_field("type", wanted)});
        }
        if (const auto* audio = instrument.find("audio")) {
            set_audio(*audio, member(path, "audio"), instrument_of(track.id), "devices.bind-audio", {target});
        }
        if (const auto* values = instrument.find("parameters")) {
            const auto state = located(path, [&] { return devices_.effective(instrument_of(track.id)); });
            set_parameters(*values, member(path, "parameters"), state,
                           [&](std::string_view id) -> const ParameterDescriptor& { return devices_.parameter(state, id); },
                           "devices.set-parameter", {target});
        }
        if (const auto* label = instrument.find("label"))
            step(path, "devices.set-label", {target, text_field("label", label->kind == Kind::null ? "" : string(*label, member(path, "label")))});
    }

    void set_audio(const Json& audio, const std::string& path, DeviceState state, const std::string& operation, const std::vector<Field>& target) {
        if (audio.kind != Kind::object) fail(path, "Expected an object of audio bindings", ErrorCode::format);
        for (const auto& [binding, asset] : audio.members) {
            const auto id = asset.kind == Kind::null ? 0 : refer(asset, member(path, binding), project().assets);
            if (bound_audio_asset(state, binding).value == id) continue;
            auto fields = target;
            fields.push_back(text_field("binding", binding));
            fields.push_back(entity_field("asset", id));
            step(member(path, binding), operation, std::move(fields));
        }
    }

    template<class Describe>
    void set_parameters(const Json& values, const std::string& path, const DeviceState& state, Describe describe,
                        const std::string& operation, const std::vector<Field>& target) {
        if (values.kind != Kind::object) fail(path, "Expected an object of parameter values", ErrorCode::format);
        std::vector<std::pair<std::string, std::vector<Field>>> operations;
        for (const auto& [id, value] : values.members) {
            const auto place = member(path, id);
            const auto& descriptor = located(place, [&]() -> const ParameterDescriptor& { return describe(id); });
            const auto wanted = parameter_value(descriptor, value, place);
            located(place, [&] { validate_parameter(descriptor, wanted); });
            if (const auto* current = device_value(state, id); current && *current == wanted) continue;
            auto fields = target;
            fields.push_back(text_field("parameter", id));
            fields.push_back(text_field("value", encode_parameter(wanted)));
            operations.emplace_back(operation, std::move(fields));
        }
        // One edit, because parameters may bound each other.
        steps(path, std::move(operations));
    }

    const std::vector<Insert>& chain(std::uint64_t channel) const {
        if (!channel) return project().master_inserts;
        for (const auto& group : project().groups) if (group.id.value == channel) return group.inserts;
        return std::ranges::find(project().tracks, TrackId{channel}, &Track::id)->inserts;
    }

    // An entry with an ID means that insert. The others take the unclaimed inserts of their type in chain order.
    void set_inserts(const Entry& channel) {
        auto wanted = entries(*channel.json, channel.path, "inserts");
        if (!channel.find("inserts")) return;
        const auto target = entity_field("channel", channel.id);
        std::set<std::uint64_t> claimed, dropped;
        const auto claim = [&](Entry& entry, std::uint64_t id) {
            if (!claimed.insert(id).second) fail(entry.path, "Two entries describe the same insert");
            entry.id = id;
        };
        for (auto& entry : wanted) {
            check_fields(*entry.json, entry.path, {"as", "id", "type", "value", "bypass", "audio", "parameters", "key", "notes", "label", "remove"});
            const auto *id = entry.find("id"), *type = entry.find("type");
            if (!id && !type) fail(entry.path, "Give a type or an id");
            if (type) (void)string(*type, member(entry.path, "type"));
            if (!id) continue;
            const auto place = member(entry.path, "id");
            const auto value = parse_id(string(*id, place), place);
            const auto slot = std::ranges::find(chain(channel.id), SlotId{value}, &Insert::id);
            if (slot == chain(channel.id).end()) {
                if (!entry.flagged("remove")) fail(place, "Unknown insert of this channel", ErrorCode::missing);
                continue;
            }
            if (type && slot->type != type->text) fail(place, "This insert is a " + slot->type);
            claim(entry, value);
            if (entry.flagged("remove")) dropped.insert(value);
        }
        for (auto& entry : wanted) {
            if (entry.id || entry.find("id") || entry.flagged("remove")) continue;
            for (const auto& slot : chain(channel.id))
                if (slot.type == entry.find("type")->text && !claimed.contains(slot.id.value)) {
                    claim(entry, slot.id.value);
                    break;
                }
        }
        // Without an ID a removal means every insert of the type that no other entry describes.
        for (const auto& entry : wanted)
            if (entry.flagged("remove") && !entry.find("id"))
                for (const auto& slot : chain(channel.id))
                    if (slot.type == entry.find("type")->text && !claimed.contains(slot.id.value)) dropped.insert(slot.id.value);
        for (const auto id : dropped) step(member(channel.path, "inserts"), "inserts.remove", {target, entity_field("slot", id)});
        for (const auto& slot : chain(channel.id))
            if (!claimed.contains(slot.id.value)) plan_.untouched.push_back({"insert", channel.id, slot.id.value, slot.type});

        std::erase_if(wanted, [](const Entry& entry) { return entry.flagged("remove"); });
        std::optional<std::uint64_t> previous;
        for (auto& entry : wanted) {
            if (!entry.id) add_insert(entry, target);
            place_after(previous, entry, channel.id, target);
            previous = entry.id;
            name(entry);
            set_insert(entry, channel.id, target);
        }
    }

    void add_insert(Entry& entry, const Field& target) {
        const auto& type = entry.find("type")->text;
        const auto* kernel = devices_.effect(type);
        const auto* value = entry.find("value");
        const auto initial = value ? integer(*value, member(entry.path, "value")) : kernel ? kernel->initial : 0;
        entry.id = step(entry.path, "inserts.add", {target, text_field("type", type), number_field("value", initial)})->created.front();
    }

    // Moves an insert right after the one listed before it, only when it comes earlier in the chain.
    void place_after(std::optional<std::uint64_t> previous, const Entry& entry, std::uint64_t channel, const Field& target) {
        if (!previous) return;
        const auto& current = chain(channel);
        const auto at = [&](std::uint64_t id) { return std::ranges::find(current, SlotId{id}, &Insert::id) - current.begin(); };
        const auto before = at(*previous);
        if (at(entry.id) < before)
            step(entry.path, "inserts.move", {target, entity_field("slot", entry.id), number_field("position", before)});
    }

    void set_insert(const Entry& entry, std::uint64_t channel, const Field& target) {
        const auto slot = entity_field("slot", entry.id);
        const auto current = [&]() -> const Insert& { return *std::ranges::find(chain(channel), SlotId{entry.id}, &Insert::id); };
        if (const auto* value = entry.find("value"))
            if (const auto wanted = integer(*value, member(entry.path, "value")); wanted != current().value)
                step(entry.path, "inserts.set", {target, slot, number_field("value", wanted)});
        if (const auto* bypass = entry.find("bypass"))
            step(entry.path, "inserts.bypass", {target, slot, number_field("bypass", boolean(*bypass, member(entry.path, "bypass")))});
        if (const auto* audio = entry.find("audio")) {
            const auto path = member(entry.path, "audio");
            if (current().state.type.empty()) fail(path, "This insert takes no audio");
            set_audio(*audio, path, current().state, "inserts.bind-audio", {target, slot});
        }
        if (const auto* values = entry.find("parameters")) {
            const auto path = member(entry.path, "parameters");
            if (current().state.type.empty()) fail(path, "This insert has a single value and no parameters");
            const auto state = located(path, [&] { return devices_.effective_effect(current().state); });
            set_parameters(*values, path, state,
                           [&](std::string_view id) -> const ParameterDescriptor& { return devices_.effect_parameter(state, id); },
                           "inserts.set-parameter", {target, slot});
        }
        if (const auto* key = entry.find("key")) set_key(entry, *key, target, slot, current().key);
        if (const auto* notes = entry.find("notes")) {
            const auto path = member(entry.path, "notes");
            std::vector<Named> tracks;
            for (const auto& track : project().tracks) tracks.push_back({track.id, track.name});
            step(path, "inserts.set-notes", {target, slot, entity_field("source", notes->kind == Kind::null ? 0 : refer(*notes, path, tracks))});
        }
        // Last, because it describes the settings above.
        if (const auto* label = entry.find("label"))
            step(entry.path, "inserts.set-label", {target, slot, text_field("label", label->kind == Kind::null ? "" : string(*label, member(entry.path, "label")))});
    }

    void set_key(const Entry& entry, const Json& key, const Field& target, const Field& slot, const InsertKey& current) {
        const auto path = member(entry.path, "key");
        std::uint64_t source{};
        bool pre{};
        if (key.kind != Kind::null) {
            check_fields(key, path, {"source", "pre"});
            const auto* from = key.find("source");
            if (!from) fail(path, "Give the track or group in \"source\"");
            source = refer(*from, member(path, "source"), sources());
            const auto* tap = key.find("pre");
            pre = tap ? boolean(*tap, member(path, "pre")) : current.channel == source && current.pre;
        }
        step(path, "inserts.set-key", {target, slot, entity_field("source", source), number_field("pre", pre)});
    }

    struct Named { TrackId id; std::string name; };
    std::vector<Named> sources() const {
        std::vector<Named> all;
        for (const auto& track : project().tracks) all.push_back({track.id, track.name});
        for (const auto& group : project().groups) all.push_back({{group.id.value}, group.name});
        return all;
    }

    void set_automation(const Entry& channel) {
        std::set<std::pair<std::uint64_t, std::string>> seen;
        for (const auto& lane : entries(*channel.json, channel.path, "automation")) {
            check_fields(*lane.json, lane.path, {"insert", "parameter", "points"});
            const auto *parameter = lane.find("parameter"), *points = lane.find("points"), *insert = lane.find("insert");
            if (!parameter || !points) fail(lane.path, "Give a parameter and its points");
            const auto place = member(lane.path, "points");
            if (points->kind != Kind::array) fail(place, "Expected an array", ErrorCode::format);
            std::uint64_t slot{};
            if (insert) {
                const auto path = member(lane.path, "insert");
                std::vector<Named> slots;
                for (const auto& item : chain(channel.id)) slots.push_back({{item.id.value}, item.type});
                slot = refer(*insert, path, slots);
            }
            const auto id = string(*parameter, member(lane.path, "parameter"));
            if (!seen.emplace(slot, id).second) fail(lane.path, "Two entries describe the same lane");
            const std::vector target{entity_field("channel", channel.id), entity_field("slot", slot), text_field("parameter", id)};
            steps(lane.path, lane_operations(*points, place, target));
        }
    }

    // A long lane continues with automation.add-points, because a record has a bounded length.
    static std::vector<std::pair<std::string, std::vector<Field>>> lane_operations(const Json& points, const std::string& path,
                                                                                   const std::vector<Field>& target) {
        std::vector<std::pair<std::string, std::vector<Field>>> operations;
        Field part{"points", "[", ""};
        const auto finish = [&] {
            auto fields = target;
            part.json += ']';
            if (part.record.empty()) part.record = "none";
            fields.push_back(std::exchange(part, {"points", "[", ""}));
            operations.emplace_back(operations.empty() ? "automation.set" : "automation.add-points", std::move(fields));
        };
        std::int64_t previous = -1;
        std::size_t count = 0;
        for (std::size_t i = 0; i < points.items.size(); ++i) {
            const auto place = path + '[' + std::to_string(i) + ']';
            const auto& point = points.items[i];
            check_fields(point, place, {"tick", "value", "curve"});
            const auto *at = point.find("tick"), *value = point.find("value"), *curve = point.find("curve");
            if (!at || !value) fail(place, "Give a tick and a value");
            const auto tick = integer(*at, member(place, "tick"));
            if (tick <= previous) fail(member(place, "tick"), "Points must be in order, one for each tick");
            previous = tick;
            const bool quantity = value->kind == Kind::string && decode_quantity(value->text);
            const auto level = quantity ? value->text : std::to_string(integer(*value, member(place, "value")));
            auto record = std::to_string(tick) + ':' + level;
            auto json = "{\"tick\":" + std::to_string(tick) + ",\"value\":" + (quantity ? json_quote(level) : level);
            if (curve) {
                const auto bend = std::to_string(integer(*curve, member(place, "curve")));
                record += '~' + bend;
                json += ",\"curve\":" + bend;
            }
            if (count == max_record_automation_points || part.record.size() + record.size() + 1 > points_per_record_bytes) {
                finish();
                count = 0;
            }
            ++count;
            part.record += (part.record.empty() ? "" : ",") + record;
            part.json += (part.json == "[" ? "" : ",") + json + '}';
        }
        if (!part.record.empty() || operations.empty()) finish();
        return operations;
    }

    void list_untouched() {
        const auto add = [&](const char* kind, const auto& items) {
            for (const auto& item : items)
                if (!channels_.contains(item.id.value)) plan_.untouched.push_back({kind, 0, item.id.value, item.name});
        };
        add("track", project().tracks);
        add("group", project().groups);
    }

    const DeviceCatalog& devices_;
    Session scratch_;
    ProjectPlan plan_;
    std::set<std::uint64_t> channels_;             // Tracks and groups the document describes.
    std::set<std::pair<bool, std::string>> pending_; // Names of the groups and tracks to create.
};

Json read_document(std::string_view text) {
    if (text.size() > max_plan_document_bytes) throw Error(ErrorCode::limit, "The document exceeds 64 KiB");
    return parse_json(text);
}

} // namespace

ProjectPlan plan_project(const Project& project, std::string_view document, const DeviceCatalog& devices) {
    return Builder(project, devices).run(read_document(document));
}

PlanTypes plan_types(std::string_view document) {
    const auto root = read_document(document);
    PlanTypes types;
    const auto collect = [](const Json* entry, std::vector<std::string>& into) {
        if (const auto* type = entry ? entry->find("type") : nullptr; type && type->kind == Kind::string) into.push_back(type->text);
    };
    const auto channel = [&](const Json& entry) {
        collect(entry.find("instrument"), types.instruments);
        if (const auto* inserts = entry.find("inserts"))
            for (const auto& insert : inserts->items) collect(&insert, types.effects);
    };
    for (const auto* list : {root.find("groups"), root.find("tracks")})
        if (list) std::ranges::for_each(list->items, channel);
    if (const auto* master = root.find("master")) channel(*master);
    return types;
}

std::vector<Command> plan_commands(const ProjectPlan& plan) {
    if (plan.steps.size() > max_batch)
        throw Error(ErrorCode::limit, "The document needs " + std::to_string(plan.steps.size()) + " operations and one edit holds " +
                                          std::to_string(max_batch) + ". Apply it in parts");
    std::string batch = "KJ-EDIT 1\n";
    for (const auto& step : plan.steps) batch += step.record + '\n';
    std::istringstream input(batch);
    return read_batch(input);
}

void write_project_plan(std::ostream& out, const ProjectPlan& plan) {
    out << "{\"stepCount\":" << plan.steps.size() << ",\"operations\":[";
    for (std::size_t i = 0; i < plan.steps.size(); ++i) {
        const auto& step = plan.steps[i];
        out << (i ? "," : "") << "{\"name\":" << json_quote(step.operation) << ",\"from\":" << json_quote(step.from) << ",\"fields\":{";
        for (std::size_t f = 0; f < step.fields.size(); ++f)
            out << (f ? "," : "") << json_quote(step.fields[f].name) << ':' << step.fields[f].value;
        out << "}}";
    }
    out << "],\"names\":";
    write_batch_names(out, plan.names);
    out << ",\"untouched\":[";
    for (std::size_t i = 0; i < plan.untouched.size(); ++i) {
        const auto& entity = plan.untouched[i];
        out << (i ? "," : "") << "{\"kind\":" << json_quote(entity.kind) << ",\"id\":\"" << entity.id << "\",";
        if (entity.kind == "insert") out << "\"channel\":\"" << entity.channel << "\",\"type\":";
        else out << "\"name\":";
        out << json_quote(entity.name) << '}';
    }
    out << "]}";
}

} // namespace kj
