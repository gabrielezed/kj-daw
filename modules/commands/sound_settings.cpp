#include <kj/sound_settings.hpp>

#include <kj/session.hpp>

#include "sound_versions.hpp"

#include <algorithm>
#include <charconv>
#include <set>
#include <utility>

namespace kj {
namespace {

using namespace std::string_literals;

[[noreturn]] void refuse(ErrorCode code, const std::string& why) { throw Error(code, why, {0, {}, "settings", {}, {}}); }

// A device with all its parameters, as the current provider reads it. One without a provider stays as it is stored.
DeviceState complete(const DeviceState& state, const DeviceCatalog& devices, bool effect) {
    if (effect ? state.type.empty() : audio_only(state)) return state;
    try { return effect ? devices.effective_effect(state) : devices.effective(state); }
    catch (const Error&) { return state; }
}
SoundContent complete(SoundContent content, const DeviceCatalog& devices) {
    upgrade_effects(content.inserts, content.automation, devices);
    content.instrument = complete(content.instrument, devices, false);
    for (auto& insert : content.inserts) insert.state = complete(insert.state, devices, true);
    return content;
}

SettingValue value_of(const ParameterValue& value) {
    return std::visit([](auto v) -> SettingValue {
        if constexpr (std::is_same_v<decltype(v), std::int32_t>) return std::int64_t{v};
        else return v;
    }, value);
}
SettingValue number(std::int64_t value) { return value; }
SettingValue counted(std::size_t count, const char* what) { return std::to_string(count) + ' ' + what; }

const DeviceParameter* parameter_of(const DeviceState& state, std::string_view id) {
    const auto found = std::ranges::find(state.parameters, id, &DeviceParameter::id);
    return found == state.parameters.end() ? nullptr : &*found;
}
// Whether the parameters say everything that differs. A plug-in also has settings without a name.
bool named(const DeviceState& a, const DeviceState& b) {
    return a.type == b.type && a.schema == b.schema && a.opaque.empty() && b.opaque.empty() && a.audio_bindings == b.audio_bindings;
}

std::vector<SlotId> shared_order(const std::vector<Insert>& chain, const std::vector<Insert>& other) {
    std::vector<SlotId> order;
    for (const auto& insert : chain)
        if (std::ranges::find(other, insert.id, &Insert::id) != other.end()) order.push_back(insert.id);
    return order;
}
std::string order_text(const std::vector<SlotId>& order) {
    std::string text;
    for (const auto id : order) text += (text.empty() ? "" : " ") + std::to_string(id.value);
    return text;
}
std::string lane_name(const Automation& lane) { return "automation/" + std::to_string(lane.slot.value) + '/' + lane.parameter; }

std::vector<SettingDifference> compare(const SoundContent& a, const SoundContent& b) {
    std::vector<SettingDifference> found;
    const auto add = [&](std::string name, SettingValue here, SettingValue there) { found.push_back({std::move(name), std::move(here), std::move(there)}); };
    const auto parameters = [&](const std::string& owner, const DeviceState& here, const DeviceState& there) {
        for (const auto& [id, value] : here.parameters) {
            const auto* other = parameter_of(there, id);
            if (!other || other->value != value) add(owner + id, value_of(value), other ? value_of(other->value) : SettingValue{});
        }
    };
    if (a.gain != b.gain) add("gain", number(a.gain), number(b.gain));
    if (a.pan != b.pan) add("pan", number(a.pan), number(b.pan));
    if (a.inverted != b.inverted) add("polarity", a.inverted, b.inverted);
    if (a.output != b.output) add("output", number(static_cast<std::int64_t>(a.output.value)), number(static_cast<std::int64_t>(b.output.value)));
    if (a.effects_bypass != b.effects_bypass) add("effects-bypass", a.effects_bypass, b.effects_bypass);
    if (a.instrument != b.instrument) {
        if (named(a.instrument, b.instrument)) parameters("instrument/parameter/", a.instrument, b.instrument);
        else add("instrument", a.instrument.type, b.instrument.type);
    }
    const auto sends = [&](const std::vector<Send>& list, const std::vector<Send>& other, bool here) {
        for (const auto& send : list) {
            const auto match = std::ranges::find(other, send.destination, &Send::destination);
            const auto name = "send/" + std::to_string(send.destination.value);
            const auto shown = [](const Send& s) -> SettingValue { return s.enabled ? SettingValue{std::int64_t{s.gain}} : SettingValue{"off"s}; };
            if (match == other.end()) here ? add(name, shown(send), {}) : add(name, {}, shown(send));
            else if (here && (send.gain != match->gain || send.pre != match->pre || send.enabled != match->enabled)) add(name, shown(send), shown(*match));
        }
    };
    sends(a.sends, b.sends, true);
    sends(b.sends, a.sends, false);
    for (const auto& insert : a.inserts) {
        const auto name = "insert/" + std::to_string(insert.id.value);
        const auto type = [](const Insert& each) { return each.state.type.empty() ? each.type : each.state.type; };
        const auto match = std::ranges::find(b.inserts, insert.id, &Insert::id);
        if (match == b.inserts.end()) { add(name, type(insert), {}); continue; }
        if (type(insert) != type(*match)) { add(name, type(insert), type(*match)); continue; }
        if (insert.bypass != match->bypass) add(name + "/bypass", insert.bypass, match->bypass);
        if (insert.key != match->key || insert.notes != match->notes)
            add(name + "/key", number(static_cast<std::int64_t>(insert.key.channel ? insert.key.channel : insert.notes.value)),
                number(static_cast<std::int64_t>(match->key.channel ? match->key.channel : match->notes.value)));
        if (insert.state == match->state && insert.value == match->value) continue;
        if (insert.value == match->value && named(insert.state, match->state)) parameters(name + "/parameter/", insert.state, match->state);
        else if (insert.state == match->state) add(name + "/settings", number(insert.value), number(match->value));
        else add(name + "/settings", "changed"s, {});
    }
    for (const auto& insert : b.inserts)
        if (std::ranges::find(a.inserts, insert.id, &Insert::id) == a.inserts.end())
            add("insert/" + std::to_string(insert.id.value), {}, insert.state.type.empty() ? insert.type : insert.state.type);
    if (const auto here = shared_order(a.inserts, b.inserts), there = shared_order(b.inserts, a.inserts); here != there)
        add("insert-order", order_text(here), order_text(there));
    // The automation of an effect that only one side has goes with the effect.
    const auto lanes = [&](const SoundContent& of, const SoundContent& other, bool here) {
        for (const auto& lane : of.automation) {
            if (lane.slot.value && std::ranges::find(other.inserts, lane.slot, &Insert::id) == other.inserts.end()) continue;
            const auto match = std::ranges::find_if(other.automation, [&](const Automation& each) { return each.slot == lane.slot && each.parameter == lane.parameter; });
            const auto points = [](const Automation& each) { return counted(each.points.size(), "points"); };
            if (match == other.automation.end()) here ? add(lane_name(lane), points(lane), {}) : add(lane_name(lane), {}, points(lane));
            else if (here && lane.points != match->points) add(lane_name(lane), points(lane), points(*match));
        }
    };
    lanes(a, b, true);
    lanes(b, a, false);
    return found;
}

// The next part of a name that has parts between slashes.
std::string_view part(std::string_view& rest) {
    const auto end = rest.find('/');
    const auto first = rest.substr(0, end);
    rest = end == rest.npos ? std::string_view{} : rest.substr(end + 1);
    return first;
}
std::uint64_t entity(std::string_view text, const std::string& name) {
    std::uint64_t id{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    if (error != std::errc{} || end != text.data() + text.size()) refuse(ErrorCode::invalid, "\"" + name + "\" does not name a setting. variants.sound-differences lists them");
    return id;
}

class Copy {
public:
    Copy(SoundContent& target, const SoundContent& source, const DeviceCatalog& catalog)
        : to(target), from(source), devices(catalog) {}

    void setting(const std::string& name) {
        auto rest = std::string_view(name);
        const auto kind = part(rest);
        if (rest.empty()) {
            if (name == "gain") to.gain = from.gain;
            else if (name == "pan") to.pan = from.pan;
            else if (name == "polarity") to.inverted = from.inverted;
            else if (name == "output") to.output = from.output;
            else if (name == "effects-bypass") to.effects_bypass = from.effects_bypass;
            else if (name == "instrument") { to.instrument = from.instrument; to.instrument_tags = from.instrument_tags; }
            else if (name == "insert-order") order();
            else unknown(name);
        }
        else if (kind == "send") send({entity(rest, name)});
        else if (kind == "instrument" && part(rest) == "parameter") parameter(to.instrument, from.instrument, rest, name);
        else if (kind == "automation") {
            const SlotId slot{entity(part(rest), name)};
            lane(slot, rest, name);
        }
        else if (kind == "insert") {
            const SlotId slot{entity(part(rest), name)};
            if (rest.empty()) { insert(slot, name); return; }
            const auto source = std::ranges::find(from.inserts, slot, &Insert::id);
            const auto target = std::ranges::find(to.inserts, slot, &Insert::id);
            if (source == from.inserts.end() || target == to.inserts.end())
                refuse(ErrorCode::missing, "Effect " + std::to_string(slot.value) + " is not in both versions. Send the effect itself: insert/" + std::to_string(slot.value));
            if (rest == "bypass") target->bypass = source->bypass;
            else if (rest == "key") { target->key = source->key; target->notes = source->notes; }
            else if (rest == "settings") { target->state = source->state; target->value = source->value; target->tags = source->tags; }
            else if (part(rest) == "parameter") parameter(target->state, source->state, rest, name);
            else unknown(name);
        }
        else unknown(name);
    }
    // Checks the devices after all their parameters arrived, because one can limit another.
    void finish() {
        if (instrument) to.instrument = devices.effective(to.instrument);
        for (auto& each : to.inserts)
            if (effects.contains(each.id)) each.state = devices.effective_effect(each.state);
    }

private:
    SoundContent& to;
    const SoundContent& from;
    const DeviceCatalog& devices;
    std::set<SlotId> effects;
    bool instrument{};

    [[noreturn]] static void unknown(const std::string& name) {
        refuse(ErrorCode::invalid, "\"" + name + "\" does not name a setting. variants.sound-differences lists them");
    }
    void parameter(DeviceState& target, const DeviceState& source, std::string_view id, const std::string& name) {
        if (target.type != source.type || target.schema != source.schema)
            refuse(ErrorCode::conflict, "The other version has another device there, so \"" + name + "\" cannot be sent alone");
        const auto* value = parameter_of(source, id);
        if (!value) refuse(ErrorCode::missing, "The device has no parameter \"" + std::string(id) + '"');
        const auto position = std::ranges::lower_bound(target.parameters, id, {}, &DeviceParameter::id);
        if (position != target.parameters.end() && position->id == id) position->value = value->value;
        else target.parameters.insert(position, *value);
        if (&target == &to.instrument) instrument = true;
        else effects.insert(std::ranges::find_if(to.inserts, [&](const Insert& each) { return &each.state == &target; })->id);
    }
    void send(GroupId destination) {
        const auto source = std::ranges::find(from.sends, destination, &Send::destination);
        const auto target = std::ranges::find(to.sends, destination, &Send::destination);
        if (source == from.sends.end()) {
            if (target == to.sends.end()) refuse(ErrorCode::missing, "Neither version has a send to group " + std::to_string(destination.value));
            to.sends.erase(target);
        } else if (target != to.sends.end()) {
            const auto id = target->id;
            *target = *source;
            target->id = id;
        } else to.sends.insert(std::ranges::lower_bound(to.sends, source->id, {}, &Send::id), *source);
    }
    // A whole effect with its automation. A new one goes behind the effect that it follows here.
    void insert(SlotId slot, const std::string& name) {
        const auto source = std::ranges::find(from.inserts, slot, &Insert::id);
        const auto target = std::ranges::find(to.inserts, slot, &Insert::id);
        if (source == from.inserts.end() && target == to.inserts.end()) refuse(ErrorCode::missing, "Neither version has \"" + name + '"');
        std::erase_if(to.automation, [&](const Automation& lane) { return lane.slot == slot; });
        if (source == from.inserts.end()) { to.inserts.erase(target); return; }
        if (target != to.inserts.end()) *target = *source;
        else {
            auto place = to.inserts.begin();
            for (auto before = source; before != from.inserts.begin();) {
                --before;
                if (const auto found = std::ranges::find(to.inserts, before->id, &Insert::id); found != to.inserts.end()) { place = found + 1; break; }
            }
            to.inserts.insert(place, *source);
        }
        for (const auto& lane : from.automation) if (lane.slot == slot) to.automation.push_back(lane);
    }
    void order() {
        const auto wanted = shared_order(from.inserts, to.inserts);
        const auto before = to.inserts;
        auto next = wanted.begin();
        for (auto& each : to.inserts)
            if (std::ranges::find(wanted, each.id) != wanted.end()) each = *std::ranges::find(before, *next++, &Insert::id);
    }
    void lane(SlotId slot, std::string_view parameter, const std::string& name) {
        const auto same = [&](const Automation& each) { return each.slot == slot && each.parameter == parameter; };
        const auto source = std::ranges::find_if(from.automation, same);
        const auto target = std::ranges::find_if(to.automation, same);
        if (source == from.automation.end() && target == to.automation.end()) refuse(ErrorCode::missing, "Neither version has \"" + name + '"');
        if (source == from.automation.end()) to.automation.erase(target);
        else if (target != to.automation.end()) *target = *source;
        else to.automation.push_back(*source);
    }
};

// Whether a list of differences names this setting, or the whole effect or device that holds it.
bool names(const std::vector<SettingDifference>& list, std::string_view setting) {
    return std::ranges::any_of(list, [&](const SettingDifference& each) {
        const std::string_view name = each.setting;
        return setting == name || (setting.size() > name.size() && setting.starts_with(name) && setting[name.size()] == '/');
    });
}

} // namespace

std::vector<SettingDifference> sound_differences(const SoundContent& here, const SoundContent& there, const DeviceCatalog& devices) {
    if (here == there) return {};
    return compare(complete(here, devices), complete(there, devices));
}

void copy_settings(SoundContent& to, const SoundContent& from, std::span<const std::string> settings, const DeviceCatalog& devices) {
    auto target = complete(to, devices);
    const auto source = complete(from, devices);
    Copy copy(target, source, devices);
    // Effects come first, so that a setting inside one that is sent in the same list finds it.
    const auto whole = [](const std::string& name) { return name.starts_with("insert/") && name.find('/', 7) == name.npos; };
    for (const auto& name : settings) if (whole(name)) copy.setting(name);
    for (const auto& name : settings) if (!whole(name)) copy.setting(name);
    copy.finish();
    to = std::move(target);
}

std::optional<SoundContent> sound_in_version(const Project& project, std::uint64_t channel, VariantId variant) {
    const auto sound = std::ranges::find(project.sounds, channel, &SoundPart::channel);
    if (sound == project.sounds.end()) return std::nullopt;
    if (sound->active == variant) return sound_of(project, channel);
    const auto version = std::ranges::find(sound->versions, variant, &SoundVersion::variant);
    return version == sound->versions.end() ? std::nullopt : std::optional(*version->content);
}

std::vector<SoundChange> sound_changes(const Project& now, std::span<const std::shared_ptr<const Project>> earlier,
                                       std::span<const std::uint64_t> channels, const DeviceCatalog& devices) {
    std::vector<SoundChange> result;
    for (const auto& sound : now.sounds) {
        if (std::ranges::find(channels, sound.channel) == channels.end()) continue;
        const auto content = complete(sound_of(now, sound.channel), devices);
        struct Other { SoundContent content; std::size_t first{}, count{}; };
        std::vector<Other> others;
        for (const auto& version : sound.versions) {
            auto& other = others.emplace_back(Other{complete(*version.content, devices), result.size(), 0});
            for (auto& difference : compare(content, other.content)) result.push_back({sound.channel, version.variant, std::move(difference)});
            other.count = result.size() - other.first;
        }
        if (std::ranges::all_of(others, [](const Other& other) { return !other.count; })) continue;
        // What this version was before, step by step, as far back as the steps go or to where it began.
        auto last = sound_of(now, sound.channel);
        std::size_t steps = 0;
        for (auto step = earlier.rbegin(); step != earlier.rend(); ++step) {
            ++steps;
            auto before = sound_in_version(**step, sound.channel, sound.active);
            if (!before) {
                // Before the first variant the channel had only what is Original now.
                const bool original = !sound.active.value && std::ranges::find((*step)->sounds, sound.channel, &SoundPart::channel) == (*step)->sounds.end();
                const auto known = SoundEditor::channels(**step);
                if (!original || std::ranges::find(known, sound.channel) == known.end()) break;
                before = sound_of(**step, sound.channel);
            }
            if (*before == last) continue;
            last = std::move(*before);
            const auto old = complete(last, devices);
            const auto changed = compare(content, old);
            for (const auto& other : others) {
                if (!other.count) continue;
                const auto apart = compare(old, other.content);
                for (auto& change : std::span(result).subspan(other.first, other.count)) {
                    if (!change.steps && names(changed, change.difference.setting)) change.steps = steps;
                    if (!names(apart, change.difference.setting)) change.behind = true;
                }
            }
        }
    }
    return result;
}

} // namespace kj
