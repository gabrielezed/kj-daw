#include <kj/project_diff.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <map>
#include <ostream>
#include <span>
#include <sstream>

namespace kj {
namespace {

std::string json_text(std::string_view text) { return json_quote(text); }

std::string number(std::int64_t value) { return std::to_string(value); }
std::string number(std::uint64_t value) { return std::to_string(value); }
std::string number(int value) { return std::to_string(value); }
std::string number(unsigned value) { return std::to_string(value); }
std::string boolean(bool value) { return value ? "true" : "false"; }

std::string parameter(const ParameterValue& value) {
    return std::visit([](auto v) -> std::string {
        using T = decltype(v);
        if constexpr (std::is_same_v<T, bool>) return boolean(v);
        else if constexpr (std::is_same_v<T, std::int32_t>) return number(int{v});
        else {
            std::ostringstream out;
            out.imbue(std::locale::classic());
            out << std::setprecision(17) << v;
            return out.str();
        }
    }, value);
}

// Detects a change of opaque plug-in state. It is not a content address.
std::string opaque(const DeviceBlob& blob) {
    std::ostringstream out;
    out << '"' << blob.size() << ':' << std::hex << std::setw(16) << std::setfill('0') << hidden_mark(blob) << '"';
    return out.str();
}

class Builder {
public:
    ProjectEntity& add(std::string kind, std::string key) {
        entities_.push_back({std::move(key), std::move(kind), {}});
        return entities_.back();
    }

    static void set(ProjectEntity& entity, std::string name, std::string value) {
        entity.fields.push_back({std::move(name), std::move(value)});
    }

    // Typed parameters, bindings and opaque state of an instrument or insert, prefixed.
    static void device(ProjectEntity& entity, const std::string& prefix, const DeviceState& state) {
        set(entity, prefix + "type", json_text(state.type));
        set(entity, prefix + "schema", number(state.schema));
        if (!state.opaque.empty()) set(entity, prefix + "opaque", opaque(state.opaque));
        for (const auto& p : state.parameters) set(entity, prefix + "parameter." + p.id, parameter(p.value));
        for (const auto& b : state.audio_bindings) set(entity, prefix + "audio." + b.id, number(b.asset.value));
    }

    // Absent tags are absent fields, so that a comparison shows only labels that somebody wrote.
    static void tags(ProjectEntity& entity, const std::string& prefix, const DeviceTags& tags, const SettingsMark& now) {
        const auto add = [&](const std::string& name, const DeviceTag& tag) {
            if (tag.text.empty()) return;
            set(entity, prefix + name, json_text(tag.text));
            if (tag.mark != now) set(entity, prefix + name + "Outdated", "true");
        };
        if (tags.empty()) return;
        add("label", tags.label);
        add("preset", tags.preset);
    }

    void inserts(const std::string& owner, const std::vector<Insert>& chain) {
        for (std::size_t i = 0; i < chain.size(); ++i) {
            const auto& insert = chain[i];
            auto& e = add("insert", owner + "/slot:" + number(insert.id.value));
            set(e, "position", number(std::uint64_t{i}));
            set(e, "type", json_text(insert.type));
            set(e, "value", number(insert.value));
            set(e, "bypass", boolean(insert.bypass));
            if (!insert.state.type.empty()) {
                set(e, "key", number(insert.key.channel));
                set(e, "keyPre", boolean(insert.key.pre));
                set(e, "notes", number(insert.notes.value));
            }
            if (insert.state != DeviceState{}) device(e, "state.", insert.state);
            if (!insert.tags.empty()) tags(e, "", insert.tags, settings_mark(insert.state, insert.value));
        }
    }

    void automation(const std::string& owner, const std::vector<Automation>& lanes) {
        for (const auto& lane : lanes) {
            auto& e = add("automation", owner + "/automation:" + number(lane.slot.value) + ':' + lane.parameter);
            points(e, lane.points);
        }
    }

    // Lanes that wait for the instrument of another sound.
    void asleep(const std::string& owner, const std::vector<Automation>& lanes) {
        for (const auto& lane : lanes)
            points(add("sleepingAutomation", owner + "/sleeping:" + lane.instrument + ':' + lane.parameter), lane.points);
    }

    static void points(ProjectEntity& entity, const std::vector<AutomationPoint>& list) {
        for (const auto& point : list) {
            set(entity, "at." + number(point.at.value), number(point.value));
            if (point.curve) set(entity, "curve." + number(point.at.value), number(point.curve));
        }
    }

    std::vector<ProjectEntity> finish() && {
        for (auto& entity : entities_) std::ranges::sort(entity.fields, {}, &EntityField::name);
        std::ranges::sort(entities_, [](const ProjectEntity& a, const ProjectEntity& b) {
            return std::tie(a.kind, a.key) < std::tie(b.kind, b.key);
        });
        return std::move(entities_);
    }

private:
    std::vector<ProjectEntity> entities_;
};

std::uint64_t mark_of(const Project& held) {
    std::uint64_t hash = 14695981039346656037ull;
    const auto add = [&](std::string_view text) {
        for (const auto c : text) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        hash = (hash ^ 0xffu) * 1099511628211ull;
    };
    for (const auto& entity : project_entities(held)) {
        add(entity.key);
        for (const auto& field : entity.fields) { add(field.name); add(field.value); }
    }
    return hash;
}

std::string hexadecimal(std::uint64_t mark) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << mark;
    return out.str();
}

// Changes with anything that a version of a part holds.
std::string content_mark(const PartContent& content) {
    Project held;
    held.sources = content.sources;
    held.tracks.push_back({{}, {}, content.clips});
    auto& track = held.tracks.front();
    track.regions = content.regions;
    held.pattern_placements = content.placements;
    for (const auto& lane : content.automation) (lane.instrument.empty() ? track.automation : track.asleep).push_back(lane);
    return hexadecimal(mark_of(held));
}

std::string_view change_name(EntityChangeKind kind) {
    constexpr std::array names{"added", "removed", "changed"};
    return names[static_cast<std::size_t>(kind)];
}

} // namespace

std::uint64_t sound_mark(const SoundContent& content) {
    Project held;
    auto& track = held.tracks.emplace_back();
    track.instrument = content.instrument;
    track.instrument_tags = content.instrument_tags;
    track.mix = {content.gain, content.pan, false, false, content.inverted};
    track.output = content.output;
    track.sends = content.sends;
    track.inserts = content.inserts;
    track.effects_bypass = content.effects_bypass;
    track.automation = content.automation;
    return mark_of(held);
}

std::vector<ProjectEntity> project_entities(const Project& project) {
    Builder b;
    auto& root = b.add("project", "project");
    Builder::set(root, "name", json_text(project.name));
    Builder::set(root, "masterGain", number(project.master_gain));
    Builder::set(root, "masterEffectsBypass", boolean(project.master_effects_bypass));
    for (const auto& tempo : project.tempos) {
        auto& e = b.add("tempo", "tempo:" + number(tempo.id.value));
        Builder::set(e, "start", number(tempo.start.value));
        Builder::set(e, "milliBpm", number(tempo.milli_bpm));
        Builder::set(e, "ramp", boolean(tempo.ramp));
    }
    for (const auto& meter : project.meters) {
        auto& e = b.add("meter", "meter:" + number(meter.id.value));
        Builder::set(e, "start", number(meter.start.value));
        Builder::set(e, "numerator", number(meter.meter.numerator));
        Builder::set(e, "denominator", number(meter.meter.denominator));
    }
    for (const auto& relation : project.relations) {
        const auto name = [](auto item) { return json_text(std::string(name_of(item))); };
        auto& e = b.add("relation", "relation:" + number(relation.id.value));
        Builder::set(e, "kind", name(relation.kind));
        Builder::set(e, "from", number(relation.from.value));
        Builder::set(e, "to", number(relation.to.value));
        Builder::set(e, "state", name(relation.state));
        Builder::set(e, "author", name(relation.author));
        Builder::set(e, "note", json_text(relation.note));
        const auto& m = relation.measured;
        Builder::set(e, "measured", !m ? std::string("null") : "{\"from\":" + number(m->from.value) + ",\"to\":" + number(m->to.value) +
            ",\"delayUs\":" + number(m->delay_us) + ",\"inverted\":" + boolean(m->inverted) + ",\"strength\":" + number(std::uint64_t{m->strength}) +
            ",\"clarity\":" + number(std::uint64_t{m->clarity}) + ",\"start\":" + number(m->start) + ",\"frames\":" + number(m->frames) +
            ",\"version\":" + number(std::uint64_t{m->version}) + '}');
    }
    for (const auto& script : project.scripts) {
        auto& e = b.add("script", "script:" + number(script.id.value));
        Builder::set(e, "name", json_text(script.name));
        Builder::set(e, "source", json_text(script.source));
        Builder::set(e, "arguments", json_text(script.arguments));
        Builder::set(e, "seed", number(script.seed));
        Builder::set(e, "runtime", json_text(script.runtime));
        const auto& made = script.results;
        Builder::set(e, "results", '[' + number(made.first) + ',' + number(made.end) + ',' + number(made.first_source) + ',' + number(made.end_source) + ']');
    }
    for (const auto& marker : project.markers) {
        auto& e = b.add("marker", "marker:" + number(marker.id.value));
        Builder::set(e, "name", json_text(marker.name));
        Builder::set(e, "start", number(marker.start.value));
        Builder::set(e, "length", number(marker.length.value));
    }
    for (const auto& asset : project.assets) {
        auto& e = b.add("asset", "asset:" + number(asset.id.value));
        Builder::set(e, "name", json_text(asset.name));
        Builder::set(e, "digest", json_text(asset.metadata.digest));
        Builder::set(e, "mediaType", json_text(asset.metadata.media_type));
        Builder::set(e, "bytes", number(asset.metadata.bytes));
        Builder::set(e, "sampleRate", number(asset.metadata.rate));
        Builder::set(e, "channels", number(asset.metadata.channels));
        Builder::set(e, "frames", number(asset.metadata.frames));
        // One value, so that a merge never mixes the first beat of one tempo with the BPM of another.
        const auto& tempo = asset.tempo;
        Builder::set(e, "tempo", json_text(tempo ? number(tempo->milli_bpm) + ':' + number(tempo->first_beat) + ':' + number(tempo->beats_per_bar) : "none"));
    }
    for (const auto& source : project.sources) {
        auto& e = b.add("source", "source:" + number(source.id.value));
        Builder::set(e, "name", json_text(source.name));
        Builder::set(e, "length", number(source.length.value));
        for (const auto& note : source.notes) {
            auto& n = b.add("note", "note:" + number(note.id.value));
            Builder::set(n, "source", number(source.id.value));
            Builder::set(n, "start", number(note.data.start.value));
            Builder::set(n, "duration", number(note.data.duration.value));
            Builder::set(n, "pitch", number(note.data.pitch));
            Builder::set(n, "velocity", number(note.data.velocity));
        }
        for (const auto& lane : source.controls) {
            auto& c = b.add("control", "source:" + number(source.id.value) + "/control:" + control_name(lane.control));
            b.points(c, lane.points);
        }
    }
    for (std::size_t i = 0; i < project.tracks.size(); ++i) {
        const auto& track = project.tracks[i];
        const auto owner = "track:" + number(track.id.value);
        auto& e = b.add("track", owner);
        Builder::set(e, "position", number(std::uint64_t{i}));
        Builder::set(e, "name", json_text(track.name));
        Builder::set(e, "parent", number(track.parent.value));
        Builder::set(e, "output", number(track.output.value));
        Builder::set(e, "midiOutput", json_text(track.midi_output.device));
        Builder::set(e, "midiOutputName", json_text(track.midi_output.name));
        Builder::set(e, "midiOutputChannel", number(track.midi_output.channel));
        Builder::set(e, "bankMsb", number(track.midi_output.msb));
        Builder::set(e, "bankLsb", number(track.midi_output.lsb));
        Builder::set(e, "program", number(track.midi_output.program));
        Builder::set(e, "midiInput", json_text(track.midi.input));
        Builder::set(e, "midiName", json_text(track.midi.name));
        Builder::set(e, "midiChannel", number(track.midi.channel));
        Builder::set(e, "role", json_text(std::string(name_of(track.role))));
        Builder::set(e, "gain", number(track.mix.gain));
        Builder::set(e, "pan", number(track.mix.pan));
        Builder::set(e, "mute", boolean(track.mix.mute));
        Builder::set(e, "inverted", boolean(track.mix.inverted));
        Builder::set(e, "input", number(track.input.first));
        Builder::set(e, "inputChannels", number(track.input.channels));
        Builder::set(e, "armed", boolean(track.input.armed));
        Builder::set(e, "monitor", boolean(track.input.monitor));
        Builder::set(e, "effectsBypass", boolean(track.effects_bypass));
        Builder::device(e, "instrument.", track.instrument);
        if (!track.instrument_tags.empty()) Builder::tags(e, "instrument.", track.instrument_tags, settings_mark(track.instrument));
        for (const auto& clip : track.clips) {
            auto& c = b.add("clip", "clip:" + number(clip.id.value));
            Builder::set(c, "track", number(track.id.value));
            Builder::set(c, "name", json_text(clip.name));
            Builder::set(c, "start", number(clip.start.value));
            Builder::set(c, "length", number(clip.length.value));
            Builder::set(c, "source", number(clip.source.value));
        }
        for (const auto& region : track.regions) {
            auto& r = b.add("audioItem", "audioItem:" + number(region.id.value));
            Builder::set(r, "track", number(track.id.value));
            Builder::set(r, "asset", number(region.asset.value));
            Builder::set(r, "start", number(region.start.value));
            Builder::set(r, "offset", number(region.offset));
            Builder::set(r, "frames", number(region.frames));
            Builder::set(r, "fadeIn", number(region.fade_in));
            Builder::set(r, "fadeOut", number(region.fade_out));
            Builder::set(r, "gain", number(region.gain));
            Builder::set(r, "muted", boolean(region.muted));
            Builder::set(r, "reversed", boolean(region.reversed));
            Builder::set(r, "colour", number(std::uint64_t{region.colour}));
            Builder::set(r, "group", number(std::uint64_t{region.group}));
            Builder::set(r, "takeGain", number(region.take_gain));
            Builder::set(r, "stretch", number(std::uint64_t{region.stretch}));
            Builder::set(r, "pitch", number(region.pitch));
            Builder::set(r, "snap", number(region.snap));
            Builder::set(r, "take", number(std::uint64_t{region.take}));
            for (std::size_t t = 0; t < region.takes.size(); ++t) {
                const auto& take = region.takes[t];
                Builder::set(r, "takes." + number(std::uint64_t{t}),
                             json_text(number(take.asset.value) + ':' + number(take.offset) + ':' + number(take.gain)));
            }
        }
        // Named by destination, which is unique on a track: a send that an older format gave another ID still matches.
        for (const auto& send : track.sends) {
            auto& s = b.add("send", owner + "/send:" + number(send.destination.value));
            Builder::set(s, "gain", number(send.gain));
            Builder::set(s, "pre", boolean(send.pre));
            Builder::set(s, "enabled", boolean(send.enabled));
        }
        b.inserts(owner, track.inserts);
        b.automation(owner, track.automation);
        b.asleep(owner, track.asleep);
    }
    for (const auto& variant : project.part_variants) {
        auto& e = b.add("variant", "variant:" + number(variant.id.value));
        Builder::set(e, "name", json_text(variant.name));
        Builder::set(e, "colour", number(std::uint64_t{variant.colour}));
        Builder::set(e, "away", boolean(variant.away));
    }
    for (const auto& kept : project.kept_audio) {
        auto& e = b.add("variantAudio", "variantAudio:" + number(kept.variant.value));
        Builder::set(e, "asset", number(kept.asset.value));
        Builder::set(e, "time", number(kept.time));
    }
    for (const auto& part : project.parts) {
        auto& e = b.add("variantPart", "variantPart:" + number(part.id.value));
        Builder::set(e, "track", number(part.track.value));
        Builder::set(e, "start", number(part.start.value));
        Builder::set(e, "length", number(part.length.value));
        Builder::set(e, "active", number(part.active.value));
        // The content that waits is one value for each version. Its count says how large, its mark that it changed.
        for (const auto& [variant, content] : part.versions) {
            std::size_t notes = 0;
            for (const auto& source : content.sources) notes += source.notes.size();
            if (part.track == pattern_row) {
                Builder::set(e, "version." + number(variant.value), json_text(number(std::uint64_t{content.placements.size()}) +
                    " patterns, mark " + content_mark(content)));
                continue;
            }
            Builder::set(e, "version." + number(variant.value), json_text(number(std::uint64_t{content.clips.size()}) + " clips, " +
                number(std::uint64_t{notes}) + " notes, " + number(std::uint64_t{content.regions.size()}) + " audio items, mark " + content_mark(content)));
        }
    }
    for (const auto& sound : project.sounds) {
        auto& e = b.add("variantSound", "variantSound:" + number(sound.id.value));
        Builder::set(e, "channel", number(sound.channel));
        Builder::set(e, "active", number(sound.active.value));
        for (const auto& [variant, content] : sound.versions)
            Builder::set(e, "version." + number(variant.value), json_text(number(std::uint64_t{content->inserts.size()}) + " effects, " +
                number(std::uint64_t{content->automation.size()}) + " automation lanes, mark " + hexadecimal(content.facts().mark)));
    }
    for (const auto& pattern : project.patterns) {
        auto& e = b.add("pattern", "pattern:" + number(pattern.id.value));
        Builder::set(e, "name", json_text(pattern.name));
        Builder::set(e, "length", number(pattern.length.value));
        for (std::size_t i = 0; i < pattern.lanes.size(); ++i) {
            const auto& lane = pattern.lanes[i];
            auto& l = b.add("patternLane", "patternLane:" + number(lane.id.value));
            Builder::set(l, "pattern", number(pattern.id.value));
            Builder::set(l, "position", number(std::uint64_t{i}));
            Builder::set(l, "name", json_text(lane.name));
            Builder::set(l, "track", number(lane.track.value));
            Builder::set(l, "source", number(lane.source.value));
        }
    }
    for (const auto& placement : project.pattern_placements) {
        auto& e = b.add("patternPlacement", "patternPlacement:" + number(placement.id.value));
        Builder::set(e, "pattern", number(placement.pattern.value));
        Builder::set(e, "start", number(placement.start.value));
    }
    for (std::size_t i = 0; i < project.groups.size(); ++i) {
        const auto& group = project.groups[i];
        const auto owner = "group:" + number(group.id.value);
        auto& e = b.add("group", owner);
        Builder::set(e, "position", number(std::uint64_t{i}));
        Builder::set(e, "name", json_text(group.name));
        Builder::set(e, "gain", number(group.gain));
        Builder::set(e, "effectsBypass", boolean(group.effects_bypass));
        b.inserts(owner, group.inserts);
        b.automation(owner, group.automation);
    }
    b.inserts("master", project.master_inserts);
    b.automation("master", project.master_automation);
    return std::move(b).finish();
}

ProjectDiff diff_projects(const Project& before, const Project& after) {
    const auto a = project_entities(before), b = project_entities(after);
    const auto order = [](const ProjectEntity& x, const ProjectEntity& y) {
        return std::tie(x.kind, x.key) < std::tie(y.kind, y.key);
    };
    const auto all = [](const ProjectEntity& entity, bool added) {
        std::vector<FieldChange> fields;
        for (const auto& field : entity.fields)
            fields.push_back({field.name, added ? std::nullopt : std::optional{field.value},
                              added ? std::optional{field.value} : std::nullopt});
        return fields;
    };
    ProjectDiff diff;
    auto i = a.begin(), j = b.begin();
    while (i != a.end() || j != b.end()) {
        if (j == b.end() || (i != a.end() && order(*i, *j))) {
            diff.changes.push_back({i->key, i->kind, EntityChangeKind::removed, all(*i, false)});
            ++i;
        } else if (i == a.end() || order(*j, *i)) {
            diff.changes.push_back({j->key, j->kind, EntityChangeKind::added, all(*j, true)});
            ++j;
        } else {
            std::vector<FieldChange> fields;
            auto f = i->fields.begin(), g = j->fields.begin();
            while (f != i->fields.end() || g != j->fields.end()) {
                if (g == j->fields.end() || (f != i->fields.end() && f->name < g->name)) {
                    fields.push_back({f->name, f->value, std::nullopt});
                    ++f;
                } else if (f == i->fields.end() || g->name < f->name) {
                    fields.push_back({g->name, std::nullopt, g->value});
                    ++g;
                } else {
                    if (f->value != g->value) fields.push_back({f->name, f->value, g->value});
                    ++f, ++g;
                }
            }
            if (!fields.empty()) diff.changes.push_back({i->key, i->kind, EntityChangeKind::changed, std::move(fields)});
            ++i, ++j;
        }
    }
    return diff;
}

namespace {
void write_summary(std::ostream& out, const ProjectDiff& diff) {
    std::map<std::string, std::array<std::size_t, 3>> summary;
    for (const auto& change : diff.changes) ++summary[change.kind][static_cast<std::size_t>(change.change)];
    out << "\"changeCount\":" << diff.changes.size() << ",\"summary\":{";
    bool first = true;
    for (const auto& [kind, counts] : summary) {
        out << (first ? "" : ",") << json_text(kind) << ":{\"added\":" << counts[0] << ",\"removed\":" << counts[1]
            << ",\"changed\":" << counts[2] << '}';
        first = false;
    }
    out << '}';
}

void write_changes(std::ostream& out, std::span<const EntityChange> changes, std::size_t field_limit) {
    out << "\"changes\":[";
    for (std::size_t c = 0; c < changes.size(); ++c) {
        const auto& change = changes[c];
        out << (c ? "," : "") << "{\"entity\":" << json_text(change.key) << ",\"kind\":" << json_text(change.kind)
            << ",\"change\":\"" << change_name(change.change) << "\",\"fields\":{";
        const auto shown = std::min(change.fields.size(), field_limit);
        for (std::size_t f = 0; f < shown; ++f) {
            const auto& field = change.fields[f];
            out << (f ? "," : "") << json_text(field.name) << ":{\"before\":" << field.before.value_or("null")
                << ",\"after\":" << field.after.value_or("null") << '}';
        }
        out << '}';
        if (shown < change.fields.size()) out << ",\"omittedFields\":" << change.fields.size() - shown;
        out << '}';
    }
    out << ']';
}
} // namespace

void write_project_diff(std::ostream& out, const ProjectDiff& diff) {
    const auto shown = std::min(diff.changes.size(), project_diff_max_entities);
    out << '{';
    write_summary(out, diff);
    out << ",\"truncated\":" << boolean(shown < diff.changes.size()) << ',';
    write_changes(out, std::span(diff.changes).first(shown), std::numeric_limits<std::size_t>::max());
    out << '}';
}

void write_revision_changes(std::ostream& out, std::uint64_t since, std::uint64_t revision, const Project* before,
                            const Project& after, const DiffPage& page) {
    out << "{\"since\":\"" << since << "\",\"revision\":\"" << revision << "\",\"available\":" << boolean(before);
    if (!before) {
        out << ",\"reason\":\"KJ no longer holds that revision. Read the project again\"}";
        return;
    }
    const auto diff = diff_projects(*before, after);
    if (page.offset > diff.changes.size()) throw Error(ErrorCode::invalid, "Invalid page range");
    const auto shown = std::span(diff.changes).subspan(page.offset, std::min(page.entities, diff.changes.size() - page.offset));
    const auto next = page.offset + shown.size();
    out << ',';
    write_summary(out, diff);
    out << ',';
    write_changes(out, shown, page.fields);
    out << ",\"nextOffset\":";
    if (next < diff.changes.size()) out << next;
    else out << "null";
    out << '}';
}

} // namespace kj
