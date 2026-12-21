#include <kj/combine.hpp>

#include <kj/api.hpp>
#include <kj/project_diff.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <charconv>
#include <map>
#include <ostream>
#include <set>
#include <sstream>

namespace kj {
namespace {

using Fields = std::map<std::string, std::string>;
using Entities = std::map<std::string, Fields>;

Entities index(const Project& project) {
    Entities result;
    for (auto& entity : project_entities(project)) {
        auto& fields = result[entity.key];
        for (auto& field : entity.fields) fields.emplace(std::move(field.name), std::move(field.value));
    }
    return result;
}

std::optional<std::string> at(const Entities& entities, const std::string& key, const std::string& field) {
    const auto entity = entities.find(key);
    if (entity == entities.end()) return std::nullopt;
    const auto value = entity->second.find(field);
    return value == entity->second.end() ? std::nullopt : std::optional{value->second};
}

// Entity keys and field values come from the extractor; a malformed one is an internal error, reported as such.
template <typename Number>
Number parse(std::string_view text, int base = 10) {
    Number value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
        throw Error(ErrorCode::invalid, "Malformed entity key or value in combination");
    return value;
}

std::string unquote(std::string_view json) {
    std::string out;
    for (std::size_t i = 1; i + 1 < json.size(); ++i) {
        if (json[i] == '\\' && i + 2 < json.size()) {
            ++i;
            if (json[i] == 'u') {
                out += static_cast<char>(parse<unsigned>(json.substr(i + 1, 4), 16));
                i += 4;
                continue;
            }
        }
        out += json[i];
    }
    return out;
}

std::string record_text(std::string_view text) {
    std::string out = "\"";
    for (const auto c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + '"';
}

// The numeric ID at the end of an entity key, or zero for keys such as "project" and automation lanes.
std::uint64_t id_of(const std::string& key) {
    const auto colon = key.rfind(':');
    if (colon == std::string::npos || key.find('/') != std::string::npos) return 0;
    return parse<std::uint64_t>(std::string_view(key).substr(colon + 1));
}

class Planner {
public:
    // `stored` is ours as committed; the scratch session applies the plan to it.
    Planner(const Project& base, const Project& ours, const Project& theirs, const Project& stored,
            std::span<const std::string> take, const DeviceCatalog& devices)
        : base_(index(base)), ours_(index(ours)), theirs_(index(theirs)), theirs_project_(theirs),
          take_(take.begin(), take.end()), scratch_(stored, devices) {}

    CombinePlan run() && {
        // Order matters: containers before contents, so created IDs are known when contents refer to them.
        for (const auto* kind : {"tempo", "meter", "project", "group", "track", "insert", "source", "note", "clip",
                                 "patternPlacement", "automation"})
            for (const auto& key : keys(kind)) entity(kind, key);
        reordered();
        for (const auto& [key, fields] : theirs_)
            if (!handled_.contains(key)) {
                const auto base = base_.find(key);
                if (base == base_.end() || base->second != fields) issue(key, "", "This kind of change is not combined yet");
            }
        for (const auto& [key, fields] : base_)
            if (!handled_.contains(key) && !theirs_.contains(key)) issue(key, "", "This kind of change is not combined yet");
        return std::move(plan_);
    }

private:
    // Positions shift when entities are added or removed, so only a change in the relative order of the
    // tracks or inserts that base and theirs share counts as a reordering, which is not combined yet.
    void reordered() {
        std::map<std::string, std::vector<std::pair<std::uint64_t, std::string>>> before, after;
        for (const auto& [key, fields] : base_) {
            const auto kind = kind_of(key);
            if ((kind != "track" && kind != "insert") || !theirs_.contains(key)) continue;
            const auto owner = kind == "track" ? std::string("tracks") : key.substr(0, key.find('/'));
            before[owner].emplace_back(parse<std::uint64_t>(fields.at("position")), key);
            after[owner].emplace_back(parse<std::uint64_t>(theirs_.at(key).at("position")), key);
        }
        for (auto& [owner, order] : before) {
            std::ranges::sort(order);
            std::ranges::sort(after[owner]);
            const auto keys = [](const auto& list) {
                std::vector<std::string> result;
                for (const auto& [position, key] : list) result.push_back(key);
                return result;
            };
            if (keys(order) != keys(after[owner])) issue(owner, "position", "Reordering is not combined yet");
        }
    }

    std::vector<std::string> keys(std::string_view kind) const {
        std::set<std::string> result;
        const auto collect = [&](const Entities& entities) {
            for (const auto& [key, fields] : entities)
                if (kind_of(key) == kind) result.insert(key);
        };
        collect(base_);
        collect(theirs_);
        return {result.begin(), result.end()};
    }

    static std::string kind_of(const std::string& key) {
        if (key.find("/automation:") != std::string::npos) return "automation";
        if (key.find("/slot:") != std::string::npos) return "insert";
        return key.substr(0, key.find(':'));
    }

    void issue(const std::string& key, const std::string& field, std::string reason) {
        plan_.unsupported.push_back({key, field, std::move(reason)});
    }

    // The ID in ours of an entity of theirs, following entities this plan creates.
    std::optional<std::uint64_t> mapped(const std::string& key) const {
        if (const auto created = created_.find(key); created != created_.end()) return created->second;
        if (ours_.contains(key) && (base_.contains(key) || !theirs_.contains(key))) return id_of(key);
        return std::nullopt;
    }

    std::optional<std::uint64_t> mapped(const std::string& kind, const std::string& id) const {
        if (id == "0") return 0;
        return mapped(kind + ':' + id);
    }

    // Applies one operation to the scratch project; returns IDs it created, or nothing when it was refused.
    std::optional<EditResult> step(const std::string& from, std::string operation,
                                   std::vector<std::pair<CombineField, std::string>> fields) {
        std::string record = operation;
        CombineStep step{std::move(operation), {}, {}, from};
        for (auto& [field, text] : fields) {
            record += ' ' + text;
            step.fields.push_back(std::move(field));
        }
        step.record = record;
        try {
            std::istringstream batch("KJ-EDIT 1\n" + record + '\n');
            const auto commands = read_batch(batch);
            auto result = scratch_.commit(scratch_.snapshot().revision, commands);
            plan_.steps.push_back(std::move(step));
            return result;
        } catch (const Error& error) {
            issue(from, "", std::string("Refused by validation: ") + error.what());
            return std::nullopt;
        }
    }

    static std::pair<CombineField, std::string> number(std::string name, std::string value) {
        return {{std::move(name), value}, value};
    }
    static std::pair<CombineField, std::string> number(std::string name, std::uint64_t value) {
        return number(std::move(name), std::to_string(value));
    }
    static std::pair<CombineField, std::string> text(std::string name, const std::string& json) {
        return {{std::move(name), json}, record_text(unquote(json))};
    }
    static std::pair<CombineField, std::string> flag(std::string name, const std::string& json) {
        return {{std::move(name), json == "true" ? "1" : "0"}, json == "true" ? "1" : "0"};
    }

    void created(const std::string& from, const std::string& kind, std::uint64_t id) {
        created_[from] = id;
        plan_.created.push_back({from, kind + ':' + std::to_string(id)});
    }

    // Three-way merge of one entity's fields; returns the fields whose value ours should take, or nothing when
    // the entity is unchanged by theirs or in conflict.
    std::optional<Fields> merged(const std::string& key) {
        const bool take = take_.contains(key);
        Fields result;
        std::set<std::string> names;
        for (const auto* entities : {&base_, &ours_, &theirs_})
            if (const auto e = entities->find(key); e != entities->end())
                for (const auto& [name, value] : e->second) names.insert(name);
        bool conflict = false;
        for (const auto& name : names) {
            if (name == "position") continue; // Order follows from additions and removals; see reordered().
            const auto b = at(base_, key, name), o = at(ours_, key, name), t = at(theirs_, key, name);
            if (t == b || t == o) continue;
            if (o != b && !take) {
                plan_.conflicts.push_back({key, name, b, o, t});
                conflict = true;
                continue;
            }
            if (t) result[name] = *t;
            else issue(key, name, "A field removed by theirs is not combined yet");
        }
        if (conflict) return std::nullopt;
        return result;
    }

    void entity(const std::string& kind, const std::string& key) {
        handled_.insert(key);
        const bool in_base = base_.contains(key), in_ours = ours_.contains(key), in_theirs = theirs_.contains(key);
        if (in_base && !in_theirs) return remove(kind, key, in_ours);
        if (!in_base && in_theirs) {
            if (in_ours && ours_.at(key) == theirs_.at(key)) return; // Added identically on both sides.
            return add(kind, key);
        }
        if (!in_theirs || theirs_.at(key) == base_.at(key)) return;
        if (!in_ours) {
            if (!take_.contains(key)) plan_.conflicts.push_back({key, "", std::nullopt, std::nullopt, std::nullopt});
            else issue(key, "", "Restoring an entity removed in ours is not combined yet");
            return;
        }
        if (const auto fields = merged(key); fields && !fields->empty()) change(kind, key, *fields);
    }

    void remove(const std::string& kind, const std::string& key, bool in_ours) {
        if (!in_ours) return; // Removed on both sides.
        if (ours_.at(key) != base_.at(key) && !take_.contains(key)) {
            plan_.conflicts.push_back({key, "", std::nullopt, std::nullopt, std::nullopt});
            return;
        }
        if (removed_with_owner(key)) return; // Removing the owner removes it.
        // Removing a track or source also removes what ours added to or changed in it: that is a conflict too.
        if (const auto content = changed_content(key); content && !take_.contains(key)) {
            plan_.conflicts.push_back({key, *content, std::nullopt, json_quote("changed in ours"), std::nullopt});
            return;
        }
        const auto id = std::to_string(id_of(key));
        static const std::map<std::string, std::pair<std::string, std::string>> removals{
            {"tempo", {"tempo.remove-point", "point"}}, {"meter", {"meter.remove-point", "point"}},
            {"track", {"tracks.remove", "track"}}, {"source", {"sources.remove", "source"}},
            {"note", {"midi.remove-note", "note"}}, {"clip", {"clips.remove", "clip"}},
            {"patternPlacement", {"pattern-placements.remove", "placement"}}};
        if (kind == "automation") return automation(key);
        const auto removal = removals.find(kind);
        if (removal == removals.end()) return issue(key, "", "Removing this kind of entity is not combined yet");
        step(key, removal->second.first, {number(removal->second.second, id)});
    }

    // The first entity of ours inside a track or source (its clips, notes, inserts, lanes, audio items or child
    // tracks) that base does not hold as it is.
    std::optional<std::string> changed_content(const std::string& owner) const {
        const auto kind = owner.substr(0, owner.find(':'));
        if (kind != "track" && kind != "source") return std::nullopt;
        const auto id = std::to_string(id_of(owner));
        for (const auto& [key, fields] : ours_) {
            if (key == owner) continue;
            const bool inside = key.starts_with(owner + '/') || at(ours_, key, kind) == id ||
                                (kind == "track" && kind_of(key) == "track" && at(ours_, key, "parent") == id);
            if (!inside) continue;
            const auto in_base = base_.find(key);
            if (in_base == base_.end() || in_base->second != fields) return key;
        }
        return std::nullopt;
    }

    // Theirs added something inside a track or source that ours removed: a conflict, not a silent drop.
    bool owner_removed_by_ours(const std::string& key, const std::string& owner) {
        if (!base_.contains(owner) || ours_.contains(owner)) return false;
        plan_.conflicts.push_back({key, owner, std::nullopt, std::nullopt, json_quote("added in theirs")});
        return true;
    }

    // True when theirs removed the entity's track or source as well.
    bool removed_with_owner(const std::string& key) const {
        const auto gone = [&](const std::string& owner) { return base_.contains(owner) && !theirs_.contains(owner); };
        if (const auto slash = key.find('/'); slash != std::string::npos) return gone(key.substr(0, slash));
        for (const auto* field : {"source", "track"})
            if (const auto value = at(base_, key, field)) {
                const auto owner = std::string(field) + ':' + *value;
                if (owner != key && gone(owner)) return true;
            }
        return false;
    }

    void add(const std::string& kind, const std::string& key) {
        const auto& f = theirs_.at(key);
        const auto get = [&](const char* name) { return f.at(name); };
        if (kind == "tempo") {
            if (const auto r = step(key, "tempo.add-point", {number("start", get("start")), number("milliBpm", get("milliBpm"))});
                r && !r->created_timing.empty()) created(key, "tempo", r->created_timing.front());
        } else if (kind == "meter") {
            if (const auto r = step(key, "meter.add-point", {number("start", get("start")), number("numerator", get("numerator")),
                                                             number("denominator", get("denominator"))});
                r && !r->created_timing.empty()) created(key, "meter", r->created_timing.front());
        } else if (kind == "track") {
            if (const auto r = step(key, "tracks.add", {text("name", get("name"))}); r && !r->created.empty()) {
                created(key, "track", r->created.front());
                // Set only what differs from the track the operation created.
                const auto fresh = index(*r->state.project).at("track:" + std::to_string(r->created.front()));
                Fields rest;
                for (const auto& [name, value] : f)
                    if (name != "position" && (!fresh.contains(name) || fresh.at(name) != value)) rest[name] = value;
                change(kind, key, rest, true);
            }
        } else if (kind == "source") {
            if (const auto r = step(key, "sources.add", {text("name", get("name")), number("length", get("length"))});
                r && !r->created_sources.empty()) created(key, "source", r->created_sources.front().value);
        } else if (kind == "note") {
            const auto source = mapped("source", get("source"));
            if (owner_removed_by_ours(key, "source:" + get("source"))) return;
            if (!source) return issue(key, "source", "The note's source is not in ours");
            if (const auto r = step(key, "sources.add-note", {number("source", *source), number("start", get("start")),
                                                               number("duration", get("duration")), number("pitch", get("pitch")),
                                                               number("velocity", get("velocity"))});
                r && !r->created.empty()) created(key, "note", r->created.front());
        } else if (kind == "clip") {
            const auto source = mapped("source", get("source")), track = mapped("track", get("track"));
            if (owner_removed_by_ours(key, "source:" + get("source")) || owner_removed_by_ours(key, "track:" + get("track")))
                return;
            if (!source || !track) return issue(key, "", "The clip's source or track is not in ours");
            const auto r = step(key, "clips.place-source", {number("source", *source), number("track", *track),
                                                            text("name", get("name")), number("start", get("start"))});
            if (!r || r->created.empty()) return;
            created(key, "clip", r->created.front());
            const auto placed = std::ranges::find_if(r->state.project->tracks, [&](const Track& t) { return t.id.value == *track; });
            const auto clip = std::ranges::find(placed->clips, ClipId{r->created.front()}, &MidiClip::id);
            if (std::to_string(clip->length.value) != get("length"))
                step(key, "clips.resize", {number("clip", r->created.front()), number("length", get("length"))});
        } else if (kind == "patternPlacement") {
            // Patterns are not combined yet, so only a pattern that base, ours and theirs share can be placed.
            const auto pattern = mapped("pattern", get("pattern"));
            if (!pattern) return issue(key, "pattern", "The placement's pattern is not shared with ours");
            if (const auto r = step(key, "pattern-placements.add", {number("pattern", *pattern), number("start", get("start"))});
                r && !r->created.empty()) created(key, "patternPlacement", r->created.front());
        } else if (kind == "automation") {
            automation(key);
        } else {
            issue(key, "", "Adding this kind of entity is not combined yet");
        }
    }

    // Ticks sort as text in the entity, so order them numerically for the operation.
    static std::string sorted_points(const Fields& fields) {
        std::vector<std::pair<std::int64_t, std::string>> list;
        for (const auto& [name, value] : fields)
            if (name.starts_with("at.")) list.emplace_back(parse<std::int64_t>(std::string_view(name).substr(3)), value);
        std::ranges::sort(list);
        std::string text;
        for (const auto& [tick, value] : list) text += (text.empty() ? "" : ",") + std::to_string(tick) + ':' + value;
        return text.empty() ? "none" : text;
    }

    void automation(const std::string& key) {
        // key: owner/automation:slot:parameter, where owner is track:N, group:N or master.
        const auto rest = key.substr(key.find("/automation:") + 12);
        const auto slot = rest.substr(0, rest.find(':')), parameter = rest.substr(rest.find(':') + 1);
        const auto channel = channel_of(key);
        if (!channel) return issue(key, "", "The lane's channel is not in ours");
        if (slot != "0" && !ours_.contains(key.substr(0, key.find('/')) + "/slot:" + slot))
            return issue(key, "", "The lane's insert is not in ours");
        const auto lane = theirs_.find(key);
        const auto list = lane == theirs_.end() ? std::string("none") : sorted_points(lane->second);
        step(key, "automation.set", {number("channel", *channel), number("slot", slot),
                                     text("parameter", record_text(parameter)), {{"points", '"' + list + '"'}, list}});
    }

    // The channel of an insert or automation key in ours: 0 for master, else the track or group ID.
    std::optional<std::uint64_t> channel_of(const std::string& key) const {
        const auto owner = key.substr(0, key.find('/'));
        if (owner == "master") return 0;
        return mapped(owner);
    }

    static std::uint64_t id_of_slot(const std::string& key) {
        return parse<std::uint64_t>(std::string_view(key).substr(key.find("/slot:") + 6));
    }

    // The device state an entity of theirs holds: a track's instrument or an insert's state.
    const DeviceState* theirs_state(const std::string& key) const {
        const auto owner = key.substr(0, key.find('/'));
        const std::vector<Insert>* chain = &theirs_project_.master_inserts;
        if (owner.starts_with("track:")) {
            const auto track = std::ranges::find(theirs_project_.tracks, id_of(owner), [](const Track& t) { return t.id.value; });
            if (track == theirs_project_.tracks.end()) return nullptr;
            if (key == owner) return &track->instrument;
            chain = &track->inserts;
        } else if (owner.starts_with("group:")) {
            const auto group = std::ranges::find(theirs_project_.groups, id_of(owner), [](const Group& g) { return g.id.value; });
            if (group == theirs_project_.groups.end()) return nullptr;
            chain = &group->inserts;
        }
        const auto insert = std::ranges::find(*chain, id_of_slot(key), [](const Insert& i) { return i.id.value; });
        return insert == chain->end() ? nullptr : &insert->state;
    }

    // Device parameters among the fields, encoded from theirs' model so value types survive.
    template <typename Set>
    void parameters(const std::string& key, const Fields& fields, std::set<std::string>& left, const std::string& prefix, Set set) {
        for (const auto& [name, v] : fields) {
            if (!name.starts_with(prefix)) continue;
            left.erase(name);
            const auto parameter = name.substr(prefix.size());
            const auto* state = theirs_state(key);
            if (!state) { issue(key, name, "The device is not in theirs"); continue; }
            const auto found = std::ranges::find(state->parameters, parameter, &DeviceParameter::id);
            if (found == state->parameters.end()) { issue(key, name, "Parameter removed by theirs"); continue; }
            set(parameter, encode_parameter(found->value));
        }
    }

    void change(const std::string& kind, const std::string& key, const Fields& fields, bool fresh = false) {
        const auto id = mapped(key);
        if (!id) return issue(key, "", "The entity is not in ours");
        const auto value = [&](const std::string& name) {
            if (const auto f = fields.find(name); f != fields.end()) return f->second;
            return fresh ? theirs_.at(key).at(name) : *at(ours_, key, name);
        };
        std::set<std::string> left;
        for (const auto& [name, v] : fields) left.insert(name);
        const auto use = [&](std::initializer_list<const char*> names) {
            bool any = false;
            for (const auto* name : names) any = left.erase(name) > 0 || any;
            return any;
        };
        if (kind == "project") {
            if (use({"masterGain"})) step(key, "master.set-gain", {number("gain", value("masterGain"))});
        } else if (kind == "tempo") {
            if (use({"milliBpm"})) step(key, "tempo.edit-point", {number("point", *id), number("milliBpm", value("milliBpm"))});
            if (use({"start"})) step(key, "tempo.move-point", {number("point", *id), number("start", value("start"))});
        } else if (kind == "meter") {
            if (use({"numerator", "denominator"}))
                step(key, "meter.edit-point", {number("point", *id), number("numerator", value("numerator")),
                                               number("denominator", value("denominator"))});
            if (use({"start"})) step(key, "meter.move-point", {number("point", *id), number("start", value("start"))});
        } else if (kind == "group") {
            if (use({"gain"})) step(key, "groups.set-gain", {number("group", *id), number("gain", value("gain"))});
        } else if (kind == "track") {
            if (use({"name"})) step(key, "tracks.rename", {number("track", *id), text("name", value("name"))});
            if (use({"gain"})) step(key, "tracks.set-gain", {number("track", *id), number("gain", value("gain"))});
            if (use({"pan"})) step(key, "tracks.set-pan", {number("track", *id), number("pan", value("pan"))});
            if (use({"mute"})) step(key, "tracks.set-mute", {number("track", *id), flag("mute", value("mute"))});
            if (use({"solo"})) step(key, "tracks.set-solo", {number("track", *id), flag("solo", value("solo"))});
            if (use({"parent"})) {
                const auto parent = mapped("track", value("parent"));
                if (parent) step(key, "tracks.set-parent", {number("track", *id), number("parent", *parent)});
                else issue(key, "parent", "The parent track is not in ours");
            }
            if (use({"output"})) {
                const auto group = mapped("group", value("output"));
                if (group) step(key, "routing.output", {number("track", *id), number("destination", *group)});
                else issue(key, "output", "The output group is not in ours");
            }
            if (use({"send", "sendGain"})) {
                const auto group = mapped("group", value("send"));
                if (group)
                    step(key, "routing.send", {number("track", *id), number("destination", *group), number("gain", value("sendGain"))});
                else issue(key, "send", "The send group is not in ours");
            }
            parameters(key, fields, left, "instrument.parameter.", [&](const std::string& parameter, const std::string& encoded) {
                step(key, "devices.set-parameter", {number("track", *id), text("parameter", record_text(parameter)),
                                                    {{"value", record_text(encoded)}, record_text(encoded)}});
            });
        } else if (kind == "insert") {
            const auto slot = std::to_string(id_of_slot(key));
            const auto channel = channel_of(key);
            if (!channel) return issue(key, "", "The insert's channel is not in ours");
            if (use({"value"}))
                step(key, "inserts.set", {number("channel", *channel), number("slot", slot), number("value", value("value"))});
            if (use({"bypass"}))
                step(key, "inserts.bypass", {number("channel", *channel), number("slot", slot), flag("bypass", value("bypass"))});
            parameters(key, fields, left, "state.parameter.", [&](const std::string& parameter, const std::string& encoded) {
                step(key, "inserts.set-parameter", {number("channel", *channel), number("slot", slot),
                                                    text("parameter", record_text(parameter)),
                                                    {{"value", record_text(encoded)}, record_text(encoded)}});
            });
        } else if (kind == "source") {
            if (use({"name"})) step(key, "sources.rename", {number("source", *id), text("name", value("name"))});
            if (use({"length"})) step(key, "sources.resize", {number("source", *id), number("length", value("length"))});
        } else if (kind == "note") {
            if (use({"start", "duration", "pitch", "velocity"}))
                step(key, "midi.edit-note", {number("note", *id), number("start", value("start")), number("duration", value("duration")),
                                             number("pitch", value("pitch")), number("velocity", value("velocity"))});
        } else if (kind == "clip") {
            if (use({"track", "start"})) {
                const auto track = mapped("track", value("track"));
                if (track) step(key, "clips.move", {number("clip", *id), number("track", *track), number("start", value("start"))});
                else issue(key, "track", "The clip's track is not in ours");
            }
            if (use({"length"})) step(key, "clips.resize", {number("clip", *id), number("length", value("length"))});
            if (use({"name"})) step(key, "clips.rename", {number("clip", *id), text("name", value("name"))});
            if (use({"source"})) {
                const auto source = mapped("source", value("source"));
                if (source) step(key, "clips.rebind-source", {number("clip", *id), number("source", *source)});
                else issue(key, "source", "The clip's source is not in ours");
            }
        } else if (kind == "patternPlacement") {
            if (use({"start"})) step(key, "pattern-placements.move", {number("placement", *id), number("start", value("start"))});
        } else if (kind == "automation") {
            left.clear();
            automation(key);
        }
        for (const auto& name : left) issue(key, name, "This field is not combined yet");
    }

    Entities base_, ours_, theirs_;
    const Project& theirs_project_;
    std::set<std::string> take_, handled_;
    std::map<std::string, std::uint64_t> created_;
    Session scratch_;
    CombinePlan plan_;
};

void write_optional(std::ostream& out, const std::optional<std::string>& value) { out << value.value_or("null"); }


// Device states as their providers read them: a sparse or older stored state and its expanded defaults are
// the same music, so they must not differ in the three-way comparison.
Project effective(Project project, const DeviceCatalog& devices) {
    const auto normalize = [&](DeviceState& state, bool effect) {
        try {
            if (effect ? devices.processor_effect(state.type) != nullptr : devices.resolve(state) != nullptr)
                state = effect ? devices.effective_effect(state) : devices.effective(state);
        } catch (const Error&) {
            // An invalid or unavailable state stays as stored; the comparison then reports it as it is.
        }
    };
    const auto chain = [&](std::vector<Insert>& inserts) {
        for (auto& insert : inserts) {
            if (insert.state == DeviceState{} && devices.processor_effect(insert.type))
                insert.state = devices.effect_defaults(insert.type);
            else normalize(insert.state, true);
        }
    };
    for (auto& track : project.tracks) {
        normalize(track.instrument, false);
        chain(track.inserts);
    }
    for (auto& group : project.groups) chain(group.inserts);
    chain(project.master_inserts);
    return project;
}

} // namespace

CombinePlan combine_projects(const Project& base, const Project& ours, const Project& theirs,
                             std::span<const std::string> take, const DeviceCatalog& devices) {
    if (take.size() > combine_max_take) throw Error(ErrorCode::limit, "Too many entities to take");
    const auto b = effective(base, devices), t = effective(theirs, devices);
    return Planner(b, effective(ours, devices), t, ours, take, devices).run();
}

void write_combine_plan(std::ostream& out, const CombinePlan& plan) {
    out << "{\"stepCount\":" << plan.steps.size() << ",\"operations\":[";
    for (std::size_t i = 0; i < plan.steps.size(); ++i) {
        const auto& step = plan.steps[i];
        out << (i ? "," : "") << "{\"name\":" << json_quote(step.operation) << ",\"from\":" << json_quote(step.from)
            << ",\"fields\":{";
        for (std::size_t f = 0; f < step.fields.size(); ++f)
            out << (f ? "," : "") << json_quote(step.fields[f].name) << ':' << step.fields[f].value;
        out << "}}";
    }
    // Batches of at most max_batch operations, committed in order against successive revisions.
    out << "],\"batches\":[";
    for (std::size_t first = 0; first < plan.steps.size() || first == 0; first += max_batch) {
        std::string batch = "KJ-EDIT 1\n";
        for (std::size_t i = first; i < std::min(plan.steps.size(), first + max_batch); ++i) batch += plan.steps[i].record + '\n';
        out << (first ? "," : "") << json_quote(batch);
    }
    out << "],\"created\":[";
    for (std::size_t i = 0; i < plan.created.size(); ++i)
        out << (i ? "," : "") << "{\"from\":" << json_quote(plan.created[i].first) << ",\"to\":"
            << json_quote(plan.created[i].second) << '}';
    out << "],\"conflicts\":[";
    for (std::size_t i = 0; i < plan.conflicts.size(); ++i) {
        const auto& c = plan.conflicts[i];
        out << (i ? "," : "") << "{\"entity\":" << json_quote(c.entity) << ",\"field\":" << json_quote(c.field)
            << ",\"base\":";
        write_optional(out, c.base);
        out << ",\"ours\":";
        write_optional(out, c.ours);
        out << ",\"theirs\":";
        write_optional(out, c.theirs);
        out << '}';
    }
    out << "],\"unsupported\":[";
    for (std::size_t i = 0; i < plan.unsupported.size(); ++i) {
        const auto& u = plan.unsupported[i];
        out << (i ? "," : "") << "{\"entity\":" << json_quote(u.entity) << ",\"field\":" << json_quote(u.field)
            << ",\"reason\":" << json_quote(u.reason) << '}';
    }
    out << "]}";
}

} // namespace kj
