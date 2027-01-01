#include <kj/combine.hpp>

#include <kj/api.hpp>
#include <kj/project_diff.hpp>
#include <kj/session.hpp>

#include "combine_versions.hpp"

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

std::string json_list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out += ',';
        out += json_quote(items[i]);
    }
    return out + ']';
}

std::uint64_t id_of_slot(const std::string& key) {
    return parse<std::uint64_t>(std::string_view(key).substr(key.find("/slot:") + 6));
}

// The numeric ID at the end of an entity key, or zero for keys such as "project" and automation lanes.
std::uint64_t id_of(const std::string& key) {
    if (key.find("/slot:") != std::string::npos) return id_of_slot(key);
    const auto colon = key.rfind(':');
    if (colon == std::string::npos || key.find('/') != std::string::npos) return 0;
    return parse<std::uint64_t>(std::string_view(key).substr(colon + 1));
}

std::vector<AudioTake> all_takes(const AudioRegion& item) {
    auto all = item.takes;
    all.insert(all.begin() + static_cast<std::ptrdiff_t>(item.take), AudioTake{item.asset, item.offset, item.take_gain});
    return all;
}

// Device states as their providers read them: a sparse or older stored state and its expanded defaults are
// the same music, so they must not differ in the three-way comparison.
Project effective(Project project, const DeviceCatalog& devices) {
    upgrade_effects(project, devices);
    const auto normalize = [&](DeviceState& state, DeviceTags& tags, bool effect) {
        try {
            if (effect ? devices.processor_effect(state.type) != nullptr : devices.resolve(state) != nullptr) {
                auto next = effect ? devices.effective_effect(state) : devices.effective(state);
                if (!tags.empty()) carry_tags(tags, settings_mark(state), settings_mark(next));
                state = std::move(next);
            }
        } catch (const Error&) {
            // An invalid or unavailable state stays as stored; the comparison then reports it as it is.
        }
    };
    const auto chain = [&](std::vector<Insert>& inserts) {
        for (auto& insert : inserts) {
            if (insert.state == DeviceState{} && devices.processor_effect(insert.type))
                insert.state = devices.effect_defaults(insert.type);
            else normalize(insert.state, insert.tags, true);
        }
    };
    for (auto& track : project.tracks) {
        normalize(track.instrument, track.instrument_tags, false);
        chain(track.inserts);
    }
    for (auto& group : project.groups) chain(group.inserts);
    chain(project.master_inserts);
    return project;
}

class Planner {
public:
    // `stored` is ours as committed; the scratch session applies the plan to it.
    Planner(const Project& base, const Project& stored, const Project& theirs,
            std::span<const std::string> take, const DeviceCatalog& devices, const MediaServices& media)
        : base_raw_(base), ours_raw_(stored), theirs_raw_(theirs), devices_(devices),
          versions_(has_versions(base) || has_versions(stored) || has_versions(theirs)),
          take_(take.begin(), take.end()), scratch_(stored, devices, media) {}

    CombinePlan run() && {
        // ADR-137: the same version plays in the projects that are compared, first Original everywhere.
        const auto base = version_of(base_raw_, {}), theirs = version_of(theirs_raw_, {});
        set(base, own_version(ours_raw_, {}), theirs);
        pass();
        if (versions_) versions(base, theirs);
        for (const auto& key : take_)
            if (!used_.contains(key) && std::ranges::find(plan_.conflicts, key, &CombineConflict::entity) == plan_.conflicts.end())
                plan_.unused_take.push_back(key);
        return std::move(plan_);
    }

private:
    // Entities keep the ID that they have in their version, so that base and theirs agree about them.
    Project version_of(const Project& project, VariantId variant) const {
        auto playing = playing_version(project, variant, devices_);
        if (const auto changed = renamed(project, playing); !changed.empty()) restore_ids(playing, changed);
        return effective(std::move(playing), devices_);
    }
    // The same for ours, whose steps name entities by the ID that they have while the version plays.
    Project own_version(const Project& project, VariantId variant) {
        auto playing = playing_version(project, variant, devices_);
        const auto changed = renamed(project, playing);
        for (const auto& item : changed) {
            created_[item.kind + ':' + std::to_string(item.waited)] = item.now;
            created_[item.kind + ':' + std::to_string(elsewhere_id + item.waited)] = item.waited;
        }
        restore_ids(playing, changed);
        return effective(std::move(playing), devices_);
    }

    void set(const Project& base, const Project& ours, const Project& theirs) {
        base_ = index(base);
        ours_ = index(ours);
        theirs_ = index(theirs);
        theirs_project_ = &theirs;
        handled_.clear();
    }

    void pass() {
        // Phase 1: additions and modifications, containers before contents, so created IDs and rebindings
        // exist before dependent steps or removals run. Patterns run before sources so patterns.resize
        // updates lane-owned sources before source diffs are evaluated.
        static constexpr std::array forward_kinds{
            "asset", "tempo", "meter", "marker", "project", "group", "track", "send", "insert", "pattern", "source", "note", "control", "clip",
            "audioItem", "patternLane", "patternPlacement", "automation", "relation", "script"};
        for (const auto* kind : forward_kinds)
            for (const auto& key : keys(kind)) entity(kind, key, false);
        // Phase 2: removals, contents before containers, so referencing clips/items/lanes and tracks are
        // removed before their sources, assets or groups.
        static constexpr std::array reverse_kinds{
            "script", "relation", "automation", "patternPlacement", "patternLane", "pattern", "audioItem", "clip", "note", "control",
            "insert", "send", "track", "group", "source", "marker", "meter", "tempo", "asset", "project"};
        for (const auto* kind : reverse_kinds)
            for (const auto& key : keys(kind)) entity(kind, key, true);
        for (const auto& [source, change] : std::exchange(shorter_, {}))
            step(change.first, "sources.resize", {number("source", source), number("length", change.second)});
        reordered();
        // Versions have rules of their own, and a lane that sleeps wakes with the sound it belongs to.
        const auto apart = [&](const std::string& key) {
            return key.starts_with("variant") || (key.find("/sleeping:") != std::string::npos && !places_only_); };
        for (const auto& [key, fields] : theirs_)
            if (!handled_.contains(key) && !apart(key)) {
                const auto base = base_.find(key);
                if (base == base_.end() || base->second != fields) issue(key, "", unrecognized(key));
            }
        for (const auto& [key, fields] : base_)
            if (!handled_.contains(key) && !apart(key) && !theirs_.contains(key)) issue(key, "", unrecognized(key));
    }

    static const char* unrecognized(const std::string& key) {
        return key.find("/sleeping:") == std::string::npos ? "Unrecognized entity kind"
                                                           : "Automation of an instrument that belongs to another version of the sound is not combined";
    }

    const Project& scratch() const { return *scratch_.snapshot().project; }

    static std::string list(const std::vector<std::uint64_t>& ids) {
        std::string out;
        for (const auto id : ids) out += (out.empty() ? "" : ",") + std::to_string(id);
        return out;
    }
    static std::pair<CombineField, std::string> ids_field(std::string name, const std::vector<std::uint64_t>& ids) {
        if (ids.empty()) return {{std::move(name), "\"all\""}, "all"};
        return {{std::move(name), '[' + list(ids) + ']'}, list(ids)};
    }
    void choose(const VersionChoice& choice) {
        if (choice.sound) {
            write("variants", "variants.select-sound", {ids_field("channels", choice.ids), number("variant", choice.variant.value)});
            return;
        }
        write("variants", "variants.select", {ids_field("tracks", choice.ids), number("start", static_cast<std::uint64_t>(choice.start.value)),
                                              number("length", static_cast<std::uint64_t>(choice.length.value)), number("variant", choice.variant.value)});
    }

    // Edits reach what plays, so the version of this pass plays before its first step.
    void enter() {
        if (!world_ || !versions_) return;
        const auto prefix = std::exchange(prefix_, {});
        for (const auto& choice : choices_for(scratch(), *world_)) choose(choice);
        prefix_ = prefix;
    }

    // Whether a version that does not play uses it, which keeps it in the project for now.
    bool waits(const std::string& kind, std::uint64_t id) {
        if (kind != "source" && kind != "pattern" && kind != "asset") return false;
        enter();
        const auto& now = scratch();
        if (kind == "source") return source_uses(now, SourceId{id}) > 0;
        if (kind == "asset") return true;
        return std::ranges::any_of(now.parts, [&](const Part& part) {
            return std::ranges::any_of(part.versions, [&](const PartVersion& version) {
                return std::ranges::find(version.content.placements, PatternId{id}, &PatternPlacement::pattern) != version.content.placements.end(); }); });
    }

    static Entities sleeping(const Entities& entities) {
        Entities result;
        for (const auto& [key, fields] : entities)
            if (key.find("/sleeping:") != std::string::npos) result.emplace(key, fields);
        return result;
    }

    // The variant of ours that one of theirs or base is. Original is the same everywhere.
    std::optional<VariantId> own_variant(VariantId variant) const {
        if (!variant.value) return variant;
        if (const auto id = mapped("variant:" + std::to_string(variant.value));
            id && std::ranges::find(scratch().part_variants, VariantId{*id}, &PartVariant::id) != scratch().part_variants.end()) return VariantId{*id};
        return std::nullopt;
    }

    // Combines what one version holds. Base is theirs with the content of base in the places of the version, so nothing
    // else can differ.
    // `old` is the version in base, and null for a new one.
    void inside_version(VariantId variant, VariantId own, Project before, const Project& after, const Project* old, bool places) {
        const auto frame = std::tuple(std::move(base_), std::move(ours_), std::move(theirs_), std::move(handled_), created_, foreign_, theirs_project_);
        // Here an ID names what it named in this version of base, even if theirs put that into Original too.
        if (old)
            for (const auto& [key, fields] : index(*old)) {
                created_.erase(key);
                foreign_.erase(key);
            }
        const auto ours = own_version(scratch(), own);
        const auto playing = playing_version(scratch(), own, devices_);
        // A source that only another version of ours plays waits with it, so this one needs a copy.
        for (const auto& place : places_of(after, variant)) {
            const auto track = std::ranges::find(after.tracks, place.track, &Track::id);
            if (track == after.tracks.end()) continue;
            for (const auto& clip : track->clips) {
                const auto key = "source:" + std::to_string(clip.source.value);
                const auto id = created_.find(key);
                if (id == created_.end() || find_source(playing, SourceId{id->second})) continue;
                std::erase_if(before.sources, [&](const MidiSource& source) { return source.id == clip.source; });
                created_.erase(id);
            }
        }
        set(before, ours, after);
        original_.reset();
        prefix_ = "variant:" + std::to_string(variant.value) + '/';
        world_ = own;
        fresh_ = !old;
        places_only_ = places;
        pass();
        places_only_ = fresh_ = false;
        world_ = VariantId{};
        prefix_.clear();
        std::tie(base_, ours_, theirs_, handled_, created_, foreign_, theirs_project_) = frame;
    }

    void add_version(const PartVariant& variant, const Project& theirs) {
        const auto key = "variant:" + std::to_string(variant.id.value);
        const auto places = places_of(theirs, variant.id);
        const auto channels = channels_of(theirs, variant.id);
        const auto name = text("name", json_quote(variant.name));
        std::vector<std::uint64_t> ids;
        const auto want = [&](std::uint64_t id, const char* kind) {
            const auto own = mapped(kind, std::to_string(id));
            if (own) ids.push_back(*own);
            else issue(key, std::string(kind) + ':' + std::to_string(id), "This is not in ours, so the version comes without it");
        };
        if (!places.empty() && !channels.empty()) return issue(key, "", "The version holds music and sound together");
        enter();
        std::set<SourceId> sources;
        std::set<PatternId> patterns;
        for (const auto& source : scratch().sources) sources.insert(source.id);
        for (const auto& pattern : scratch().patterns) patterns.insert(pattern.id);
        std::optional<EditResult> tried;
        if (!places.empty()) {
            for (const auto& place : places) {
                if (place.start != places.front().start || place.end != places.front().end)
                    return issue(key, "", "The version covers another range on each track");
                want(place.track.value, "track");
            }
            if (ids.empty()) return;
            tried = step(key, "variants.try", {ids_field("tracks", ids), number("start", static_cast<std::uint64_t>(places.front().start.value)),
                                               number("length", static_cast<std::uint64_t>(places.front().end.value - places.front().start.value)), name});
        } else {
            for (const auto channel : channels)
                want(channel, std::ranges::find(theirs.groups, GroupId{channel}, &Group::id) != theirs.groups.end() ? "group" : "track");
            if (ids.empty()) return;
            tried = step(key, "variants.try-sound", {ids_field("channels", ids), name});
        }
        if (!tried) return;
        const auto own = scratch().part_variants.back().id;
        created(key, "variant", own.value);
        std::vector<SourceId> copied_sources;
        std::vector<PatternId> copied_patterns;
        for (const auto& source : scratch().sources)
            if (!sources.contains(source.id)) copied_sources.push_back(source.id);
        for (const auto& pattern : scratch().patterns)
            if (!patterns.contains(pattern.id)) copied_patterns.push_back(pattern.id);
        // It is a copy of Original in ours. What theirs did to its own copy of Original makes the version.
        inside_version(variant.id, own, theirs, version_of(theirs_raw_, variant.id), nullptr, !places.empty());
        world_ = own;
        for (const auto id : copied_patterns)
            if (std::ranges::find(scratch().pattern_placements, id, &PatternPlacement::pattern) == scratch().pattern_placements.end())
                step(key, "patterns.remove", {number("pattern", id.value)});
        for (const auto id : copied_sources)
            if (find_source(scratch(), id) && !source_uses(scratch(), id)) step(key, "sources.remove", {number("source", id.value)});
        world_ = VariantId{};
        if (variant.colour) step(key, "variants.set-colour", {number("variant", own.value), number("colour", std::uint64_t{variant.colour})});
        if (variant.away) step(key, "variants.put-away", {number("variant", own.value), flag("away", "true")});
    }

    void versions(const Project& base, const Project& theirs) {
        for (const auto& [key, fields] : theirs_)
            if (!base_.contains(key)) foreign_.insert(key);
        const auto key_of = [](VariantId id) { return "variant:" + std::to_string(id.value); };
        // With Original playing, so that every version waits.
        const auto waiting_base = playing_version(base_raw_, {}, devices_), waiting_ours = playing_version(ours_raw_, {}, devices_),
                   waiting_theirs = playing_version(theirs_raw_, {}, devices_);
        const auto differs = [&](const Project& a, const Project& b, VariantId id) {
            const auto x = std::ranges::find(a.part_variants, id, &PartVariant::id), y = std::ranges::find(b.part_variants, id, &PartVariant::id);
            return x == a.part_variants.end() || y == b.part_variants.end() || *x != *y || !same_content(a, b, id);
        };
        const auto gone = [&](const std::string& key) { conflict({key, "", std::nullopt, std::nullopt, std::nullopt}); };
        for (const auto& variant : base.part_variants) {
            const auto key = key_of(variant.id);
            const bool in_ours = ours_.contains(key), in_theirs = theirs_.contains(key);
            if (!in_theirs) {
                if (!in_ours) continue;
                if (differs(waiting_base, waiting_ours, variant.id) && !taken(key)) gone(key);
                else later_.push_back({"", key, "variants.remove", "variant", std::to_string(variant.id.value)});
                continue;
            }
            const auto& now = *std::ranges::find(theirs.part_variants, variant.id, &PartVariant::id);
            if (!in_ours) {
                if (!differs(waiting_base, waiting_theirs, variant.id)) continue;
                if (taken(key)) add_version(now, theirs);
                else gone(key);
                continue;
            }
            const auto places = places_of(theirs, variant.id);
            const auto channels = channels_of(theirs, variant.id);
            if (!same_content(waiting_base, waiting_theirs, variant.id) || (!channels.empty() && sleeping(base_) != sleeping(theirs_))) {
                const auto after = version_of(theirs_raw_, variant.id), old = version_of(base_raw_, variant.id);
                auto before = after;
                auto all = places_of(base, variant.id);
                all.insert(all.end(), places.begin(), places.end());
                take_places(before, old, theirs, base, all);
                take_sounds(before, old, base, channels);
                inside_version(variant.id, variant.id, before, after, &old, channels.empty());
            }
            if (const auto fields = merged("variant", key)) {
                const auto id = number("variant", variant.id.value);
                if (fields->contains("name")) step(key, "variants.rename", {id, text("name", fields->at("name"))});
                if (fields->contains("colour")) step(key, "variants.set-colour", {id, number("colour", fields->at("colour"))});
                if (fields->contains("away")) step(key, "variants.put-away", {id, flag("away", fields->at("away"))});
            }
        }
        for (const auto& variant : theirs.part_variants) {
            const auto key = key_of(variant.id);
            if (base_.contains(key)) continue;
            if (ours_.contains(key) && !differs(waiting_ours, waiting_theirs, variant.id)) created_[key] = variant.id.value; // Added identically on both sides.
            else add_version(variant, theirs);
        }
        kept_audio();
        for (const auto& removal : std::exchange(later_, {})) {
            // Patterns and sources of a version are free once it is gone.
            if (removal.operation != "variants.remove") later_.push_back(removal);
            else step(removal.key, removal.operation, {number(removal.field, removal.id)});
        }
        for (const auto* kind : {"pattern", "source", "asset"})
            for (const auto& removal : later_) {
                if (kind_of(removal.key) != kind) continue;
                const auto id = parse<std::uint64_t>(removal.id);
                const auto& now = scratch();
                const bool there = kind_of(removal.key) == "pattern" ? find_pattern(now, PatternId{id}) != nullptr
                                 : kind_of(removal.key) == "source"  ? find_source(now, SourceId{id}) != nullptr
                                                                     : find_asset(now, AudioAssetId{id}) != nullptr;
                // A source that only a waiting version of theirs still plays has left its list of sources, but not the song.
                const auto from = std::pair(kind_of(removal.key), id_of(removal.key) % elsewhere_id);
                if (from.first == "source" && source_uses(now, SourceId{id}) &&
                    (find_source(theirs_raw_, SourceId{from.second}) || std::ranges::any_of(theirs_raw_.parts, [&](const Part& part) {
                        return std::ranges::any_of(part.versions, [&](const PartVersion& version) {
                            return std::ranges::binary_search(version.content.sources, SourceId{from.second}, {}, &MidiSource::id); }); })))
                    continue;
                prefix_ = removal.prefix;
                if (there) step(removal.key, removal.operation, {number(removal.field, removal.id)});
                prefix_.clear();
            }
        playing();
    }

    // ADR-134: the audio itself comes only when ours has the recording.
    void kept_audio() {
        for (const auto& key : keys("variantAudio")) {
            const auto own = own_variant({id_of(key)});
            const bool in_theirs = theirs_.contains(key), in_base = base_.contains(key);
            if (!own || (in_base && in_theirs && base_.at(key) == theirs_.at(key))) continue;
            const auto held = ours_.find("variantAudio:" + std::to_string(own->value));
            const bool in_ours = held != ours_.end();
            if (in_ours && in_theirs && held->second == theirs_.at(key)) continue;
            if (!in_ours && !in_theirs) continue;
            if ((in_ours != in_base || (in_ours && held->second != base_.at(key))) && !taken(key)) {
                conflict({key, "", std::nullopt, std::nullopt, std::nullopt});
                continue;
            }
            const auto variant = number("variant", own->value);
            if (!in_theirs) {
                step(key, "variants.forget-audio", {variant});
            } else if (const auto asset = mapped("asset", theirs_.at(key).at("asset"))) {
                step(key, "variants.keep-audio", {variant, number("asset", *asset), number("time", theirs_.at(key).at("time"))});
            } else {
                issue(key, "asset", "The recording of the kept audio is not in ours");
            }
        }
    }

    template<class Items, class Match> static VariantId active_in(const Items& items, Match match) {
        const auto found = std::ranges::find_if(items, match);
        return found == items.end() ? VariantId{} : found->active;
    }
    // What plays in the end: the choice of ours, or the one of theirs where only theirs chose again.
    VariantId wanted(const std::string& key, VariantId base, VariantId ours, VariantId theirs) {
        const auto t = own_variant(theirs);
        if (!t || *t == ours || theirs == base) return ours;
        if (ours == base || taken(key)) return *t;
        conflict({key, "active", std::to_string(base.value), std::to_string(ours.value), std::to_string(t->value)});
        return ours;
    }
    void playing() {
        std::map<std::uint64_t, std::uint64_t> origin{{0, 0}}; // From rows and channels of ours to those of theirs.
        for (const auto& track : theirs_raw_.tracks)
            if (const auto own = mapped("track", std::to_string(track.id.value))) origin[*own] = track.id.value;
        for (const auto& group : theirs_raw_.groups)
            if (const auto own = mapped("group", std::to_string(group.id.value))) origin[*own] = group.id.value;
        const auto now = scratch_.snapshot().project;
        std::vector<VersionChoice> choices;
        const auto choose_later = [&](VersionChoice choice) {
            for (auto& other : choices)
                if (other.sound == choice.sound && other.start == choice.start && other.length == choice.length && other.variant == choice.variant &&
                    other.ids.size() < max_batch) {
                    other.ids.push_back(choice.ids.front());
                    return;
                }
            choices.push_back(std::move(choice));
        };
        for (const auto& sound : now->sounds) {
            const auto from = origin.find(sound.channel);
            const auto active = [&](const Project& project, std::uint64_t channel) {
                return active_in(project.sounds, [&](const SoundPart& item) { return item.channel == channel; }); };
            auto want = active(ours_raw_, sound.channel);
            if (from != origin.end()) {
                const auto theirs = std::ranges::find(theirs_raw_.sounds, from->second, &SoundPart::channel);
                want = wanted("variantSound:" + std::to_string(theirs == theirs_raw_.sounds.end() ? sound.id.value : theirs->id.value),
                              active(base_raw_, from->second), want, active(theirs_raw_, from->second));
            }
            if (!holds(sound, want)) want = {};
            if (want != sound.active) choose_later({true, {sound.channel}, {}, {}, want});
        }
        for (const auto& part : now->parts) {
            const auto from = origin.find(part.track.value);
            std::set<Tick> edges{part.start};
            const auto cut = [&](const Project& project, std::uint64_t row) {
                for (const auto& other : project.parts)
                    if (other.track.value == row)
                        for (const auto at : {other.start, other.end()})
                            if (at > part.start && at < part.end()) edges.insert(at);
            };
            cut(ours_raw_, part.track.value);
            if (from != origin.end()) cut(theirs_raw_, from->second);
            const auto at_place = [&](const Project& project, std::uint64_t row, Tick at) {
                return active_in(project.parts, [&](const Part& item) { return item.track.value == row && at >= item.start && at < item.end(); }); };
            std::vector<std::pair<Tick, VariantId>> wants;
            for (const auto at : edges) {
                auto want = at_place(ours_raw_, part.track.value, at);
                if (from != origin.end()) {
                    const auto theirs = std::ranges::find_if(theirs_raw_.parts, [&](const Part& item) {
                        return item.track.value == from->second && at >= item.start && at < item.end(); });
                    want = wanted("variantPart:" + std::to_string(theirs == theirs_raw_.parts.end() ? part.id.value : theirs->id.value),
                                  at_place(base_raw_, from->second, at), want, at_place(theirs_raw_, from->second, at));
                }
                if (!holds(part, want)) want = {};
                if (wants.empty() || wants.back().second != want) wants.emplace_back(at, want);
            }
            for (std::size_t i = 0; i < wants.size(); ++i) {
                const auto end = i + 1 < wants.size() ? wants[i + 1].first : part.end();
                if (wants[i].second != part.active)
                    choose_later({false, {part.track.value}, wants[i].first, {end.value - wants[i].first.value}, wants[i].second});
            }
        }
        for (const auto& choice : choices) choose(choice);
        // Changes that no operation can write leave nothing but a round of choices.
        const auto active = [](const Project& project) {
            std::vector<std::pair<std::uint64_t, VariantId>> all;
            for (const auto& part : project.parts) all.emplace_back(part.id.value, part.active);
            for (const auto& sound : project.sounds) all.emplace_back(sound.id.value, sound.active);
            return all;
        };
        if (std::ranges::all_of(plan_.steps, [](const CombineStep& step) { return step.from == "variants"; }) && active(scratch()) == active(ours_raw_))
            plan_.steps.clear();
    }

    // The key as callers know it: inside a version, and with the ID that the project shows.
    std::string full(const std::string& key) const {
        const auto colon = key.rfind(':');
        if (colon != std::string::npos && key.find('/') == std::string::npos) {
            const auto id = parse<std::uint64_t>(std::string_view(key).substr(colon + 1));
            if (id >= elsewhere_id) return prefix_ + key.substr(0, colon + 1) + std::to_string(id - elsewhere_id);
        }
        return prefix_ + key;
    }

    // Whether the caller resolved this conflict in favor of theirs. Ask only where there is one.
    bool taken(const std::string& key) {
        if (fresh_) return true;
        if (!take_.contains(full(key))) return false;
        used_.insert(full(key));
        return true;
    }

    void conflict(CombineConflict found) {
        found.entity = full(found.entity);
        plan_.conflicts.push_back(std::move(found));
    }

    static std::string kind_of(const std::string& key) {
        if (key.find("/automation:") != std::string::npos) return "automation";
        if (key.find("/control:") != std::string::npos) return "control";
        if (key.find("/slot:") != std::string::npos) return "insert";
        if (key.find("/send:") != std::string::npos) return "send";
        return key.substr(0, key.find(':'));
    }

    // Order entity keys so containers added in theirs precede their children (for example parent tracks
    // before child tracks, and inserts/lanes in their target position order).
    std::vector<std::string> keys(std::string_view kind) const {
        std::set<std::string> seen;
        const auto collect = [&](const Entities& entities) {
            for (const auto& [key, fields] : entities)
                if (kind_of(key) == kind) seen.insert(key);
        };
        collect(base_);
        collect(theirs_);
        std::vector<std::string> result(seen.begin(), seen.end());
        if (kind == "track" || kind == "insert" || kind == "patternLane" || kind == "group") {
            const auto pos = [&](const std::string& key) -> std::pair<int, std::uint64_t> {
                if (const auto p = at(theirs_, key, "position")) return {0, parse<std::uint64_t>(*p)};
                if (const auto p = at(base_, key, "position")) return {1, parse<std::uint64_t>(*p)};
                return {2, 0};
            };
            std::ranges::sort(result, [&](const std::string& a, const std::string& b) {
                const auto pa = pos(a), pb = pos(b);
                if (pa != pb) return pa < pb;
                return a < b;
            });
        }
        return result;
    }

    void issue(const std::string& key, const std::string& field, std::string reason) {
        plan_.unsupported.push_back({full(key), field, std::move(reason)});
    }

    // The ID in ours of an entity of theirs, following entities this plan creates.
    std::optional<std::uint64_t> mapped(const std::string& key) const {
        if (const auto created = created_.find(key); created != created_.end()) return created->second;
        if (foreign_.contains(key)) return std::nullopt; // Ours can have another entity with the same ID.
        if (ours_.contains(key) && (base_.contains(key) || !theirs_.contains(key))) return id_of(key);
        return std::nullopt;
    }

    std::optional<std::uint64_t> mapped(const std::string& kind, const std::string& id) const {
        if (id == "0") return 0;
        return mapped(kind + ':' + id);
    }

    // The key in ours of an entity that base and theirs have. In a new version, base is Original of theirs.
    std::optional<std::string> mine(const std::string& key) const {
        if (!fresh_) return key;
        const auto slash = key.find('/');
        if (slash == std::string::npos) {
            if (key.find(':') == std::string::npos) return key;
            const auto id = mapped(key);
            return id ? std::optional(kind_of(key) + ':' + std::to_string(*id)) : std::nullopt;
        }
        const auto owner = mine(key.substr(0, slash));
        if (!owner) return std::nullopt;
        const auto colon = key.find(':', slash);
        const auto name = key.substr(slash, colon - slash + 1), rest = key.substr(colon + 1);
        const auto with = [&](std::optional<std::uint64_t> id) { return id ? std::optional(*owner + name + std::to_string(*id)) : std::nullopt; };
        if (name == "/slot:") return with(mapped(key));
        if (name == "/send:") return with(mapped("group", rest));
        if (name != "/automation:") return *owner + name + rest;
        const auto end = rest.find(':');
        const auto slot = rest.substr(0, end);
        const auto id = slot == "0" ? std::optional<std::uint64_t>{0} : mapped(key.substr(0, slash) + "/slot:" + slot);
        return id ? std::optional(*owner + name + std::to_string(*id) + rest.substr(end)) : std::nullopt;
    }

    // Applies one operation to the scratch project; returns IDs it created, or nothing when it was refused.
    std::optional<EditResult> step(const std::string& from, std::string operation,
                                   std::vector<std::pair<CombineField, std::string>> fields) {
        enter();
        return write(from, std::move(operation), std::move(fields));
    }

    std::optional<EditResult> write(const std::string& from, std::string operation, std::vector<std::pair<CombineField, std::string>> fields) {
        std::string record = operation;
        CombineStep step{std::move(operation), {}, {}, full(from)};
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
    static std::pair<CombineField, std::string> number(std::string name, int value) {
        return number(std::move(name), std::to_string(value));
    }
    static std::pair<CombineField, std::string> text(std::string name, const std::string& json) {
        return {{std::move(name), json}, record_text(unquote(json))};
    }
    static std::pair<CombineField, std::string> long_text(std::string name, std::string_view text) {
        return {{std::move(name), json_quote(text)}, record_text(escape_lines(text))};
    }
    static std::pair<CombineField, std::string> flag(std::string name, const std::string& json) {
        return {{std::move(name), json == "true" ? "1" : "0"}, json == "true" ? "1" : "0"};
    }

    void created(const std::string& from, const std::string& kind, std::uint64_t id) {
        created_[from] = id;
        plan_.created.push_back({full(from), kind + ':' + std::to_string(id)});
    }

    void created_insert(const std::string& from, const std::string& mapped_owner, std::uint64_t slot_id) {
        created_[from] = slot_id;
        plan_.created.push_back({full(from), mapped_owner + "/slot:" + std::to_string(slot_id)});
    }

    // Reorder elements in `current` so that the subsequence `desired` appears in `desired` order,
    // without disturbing unrelated elements added in ours.
    template <typename CurrentFn, typename MoveFn>
    void apply_relative_order(const std::vector<std::uint64_t>& desired, CurrentFn current_ids, MoveFn move_to) {
        if (desired.size() < 2) return;
        std::set<std::uint64_t> desired_set(desired.begin(), desired.end());
        for (std::size_t i = 0; i < desired.size(); ++i) {
            const auto cur = current_ids();
            const auto pos_of = [&](std::uint64_t id) -> std::optional<std::size_t> {
                const auto it = std::ranges::find(cur, id);
                return it == cur.end() ? std::nullopt : std::optional<std::size_t>{static_cast<std::size_t>(it - cur.begin())};
            };
            const auto idx = pos_of(desired[i]);
            if (!idx) continue;
            if (i == 0) {
                std::size_t min_idx = *idx;
                for (std::size_t j = 1; j < desired.size(); ++j)
                    if (const auto other = pos_of(desired[j])) min_idx = std::min(min_idx, *other);
                if (*idx != min_idx) move_to(desired[i], min_idx);
            } else {
                const auto prev = pos_of(desired[i - 1]);
                if (!prev) continue;
                bool out_of_order = *idx < *prev;
                if (!out_of_order) {
                    for (std::size_t j = i + 1; j < desired.size(); ++j) {
                        if (const auto later = pos_of(desired[j]); later && *later < *idx) {
                            out_of_order = true;
                            break;
                        }
                    }
                }
                if (out_of_order) {
                    const std::size_t target = *idx < *prev ? *prev : *prev + 1;
                    move_to(desired[i], target);
                }
            }
        }
    }

    // Compare relative order of shared items across base, ours and theirs; emit moves when only theirs
    // reordered (or `take` resolves a conflict), and report a conflict when both sides reordered differently.
    void reordered() {
        const auto current_project = [&]() -> const Project& { return *scratch_.snapshot().project; };

        // 1. Track reordering, per sibling group (mapped parent ID).
        {
            std::map<std::uint64_t, std::vector<std::string>> shared_by_parent;
            std::map<std::uint64_t, std::vector<std::pair<std::uint64_t, std::uint64_t>>> desired_by_parent;
            const auto& proj = current_project();
            for (const auto& [key, fields] : theirs_) {
                if (kind_of(key) != "track") continue;
                const auto mapped_track = mapped(key);
                if (!mapped_track) continue;
                const auto live = std::ranges::find(proj.tracks, TrackId{*mapped_track}, &Track::id);
                if (live == proj.tracks.end()) continue;
                const auto parent_id = live->parent.value;
                const auto theirs_parent = mapped("track", fields.at("parent"));
                if (!theirs_parent || *theirs_parent != parent_id) continue;
                desired_by_parent[parent_id].emplace_back(parse<std::uint64_t>(fields.at("position")), *mapped_track);
                if (base_.contains(key) && ours_.contains(key)) {
                    const auto base_parent = mapped("track", base_.at(key).at("parent"));
                    const auto ours_parent = mapped("track", ours_.at(key).at("parent"));
                    if (base_parent == parent_id && ours_parent == parent_id) shared_by_parent[parent_id].push_back(key);
                }
            }
            for (auto& [parent_id, desired_pairs] : desired_by_parent) {
                const std::string conflict_key = parent_id == 0 ? "tracks" : "track:" + std::to_string(parent_id);
                const auto& shared = shared_by_parent[parent_id];
                const auto order_in = [&](const Entities& e) {
                    std::vector<std::pair<std::uint64_t, std::string>> list;
                    for (const auto& k : shared) list.emplace_back(parse<std::uint64_t>(e.at(k).at("position")), k);
                    std::ranges::sort(list);
                    std::vector<std::string> out;
                    for (const auto& [p, k] : list) out.push_back(k);
                    return out;
                };
                const auto ob = order_in(base_), oo = order_in(ours_), ot = order_in(theirs_);
                if (ot != ob && ot != oo && oo != ob && !taken(conflict_key)) {
                    conflict({conflict_key, "position", json_list(ob), json_list(oo), json_list(ot)});
                    continue;
                }
                const bool theirs_changed_shared = (ot != ob && ot != oo);
                const bool has_created = std::ranges::any_of(desired_pairs, [&](const auto& pair) {
                    return !ours_.contains("track:" + std::to_string(pair.second));
                });
                if (!theirs_changed_shared && !has_created) continue;
                std::ranges::sort(desired_pairs);
                std::vector<std::uint64_t> desired;
                for (const auto& [p, tid] : desired_pairs) desired.push_back(tid);
                apply_relative_order(
                    desired,
                    [&] {
                        std::vector<std::uint64_t> sibs;
                        for (const auto& t : current_project().tracks)
                            if (t.parent.value == parent_id) sibs.push_back(t.id.value);
                        return sibs;
                    },
                    [&](std::uint64_t tid, std::size_t pos) {
                        step(conflict_key, "tracks.move",
                             {number("track", tid), number("parent", parent_id), number("position", std::uint64_t{pos})});
                    });
            }
        }

        // 2. Insert reordering, per channel (track:N, group:N, master).
        {
            std::map<std::string, std::vector<std::string>> shared_by_owner;
            std::map<std::string, std::vector<std::pair<std::uint64_t, std::uint64_t>>> desired_by_owner;
            std::map<std::string, std::uint64_t> owner_channel;
            const auto chain_of = [&](std::uint64_t channel) -> const std::vector<Insert>* {
                const auto& proj = current_project();
                if (channel == 0) return &proj.master_inserts;
                if (const auto t = std::ranges::find(proj.tracks, TrackId{channel}, &Track::id); t != proj.tracks.end())
                    return &t->inserts;
                if (const auto g = std::ranges::find(proj.groups, GroupId{channel}, &Group::id); g != proj.groups.end())
                    return &g->inserts;
                return nullptr;
            };
            for (const auto& [key, fields] : theirs_) {
                if (kind_of(key) != "insert") continue;
                const auto channel = channel_of(key);
                const auto slot = mapped(key);
                if (!channel || !slot) continue;
                const auto* chain = chain_of(*channel);
                if (!chain || std::ranges::find(*chain, SlotId{*slot}, &Insert::id) == chain->end()) continue;
                const auto owner = key.substr(0, key.find('/'));
                owner_channel[owner] = *channel;
                desired_by_owner[owner].emplace_back(parse<std::uint64_t>(fields.at("position")), *slot);
                if (base_.contains(key) && ours_.contains(key)) shared_by_owner[owner].push_back(key);
            }
            for (auto& [owner, desired_pairs] : desired_by_owner) {
                const auto channel = owner_channel[owner];
                const auto& shared = shared_by_owner[owner];
                const auto order_in = [&](const Entities& e) {
                    std::vector<std::pair<std::uint64_t, std::string>> list;
                    for (const auto& k : shared) list.emplace_back(parse<std::uint64_t>(e.at(k).at("position")), k);
                    std::ranges::sort(list);
                    std::vector<std::string> out;
                    for (const auto& [p, k] : list) out.push_back(k);
                    return out;
                };
                const auto ob = order_in(base_), oo = order_in(ours_), ot = order_in(theirs_);
                if (ot != ob && ot != oo && oo != ob && !taken(owner)) {
                    conflict({owner, "position", json_list(ob), json_list(oo), json_list(ot)});
                    continue;
                }
                const bool theirs_changed_shared = (ot != ob && ot != oo);
                const bool has_created = desired_pairs.size() > shared.size();
                if (!theirs_changed_shared && !has_created) continue;
                std::ranges::sort(desired_pairs);
                std::vector<std::uint64_t> desired;
                for (const auto& [p, sid] : desired_pairs) desired.push_back(sid);
                apply_relative_order(
                    desired,
                    [&] {
                        std::vector<std::uint64_t> slots;
                        if (const auto* chain = chain_of(channel))
                            for (const auto& ins : *chain) slots.push_back(ins.id.value);
                        return slots;
                    },
                    [&](std::uint64_t sid, std::size_t pos) {
                        step(owner, "inserts.move",
                             {number("channel", channel), number("slot", sid), number("position", std::uint64_t{pos})});
                    });
            }
        }

        // 3. Pattern lane reordering, per pattern.
        {
            std::map<std::uint64_t, std::vector<std::string>> shared_by_pattern;
            std::map<std::uint64_t, std::vector<std::pair<std::uint64_t, std::uint64_t>>> desired_by_pattern;
            std::map<std::uint64_t, std::string> pattern_conflict_key;
            for (const auto& [key, fields] : theirs_) {
                if (kind_of(key) != "patternLane") continue;
                const auto pat_id = mapped("pattern", fields.at("pattern"));
                const auto lane_id = mapped(key);
                if (!pat_id || !lane_id) continue;
                const auto* pat = find_pattern(current_project(), PatternId{*pat_id});
                if (!pat || std::ranges::find(pat->lanes, PatternLaneId{*lane_id}, &PatternLane::id) == pat->lanes.end())
                    continue;
                pattern_conflict_key[*pat_id] = "pattern:" + fields.at("pattern");
                desired_by_pattern[*pat_id].emplace_back(parse<std::uint64_t>(fields.at("position")), *lane_id);
                if (base_.contains(key) && ours_.contains(key)) shared_by_pattern[*pat_id].push_back(key);
            }
            for (auto& [pat_id, desired_pairs] : desired_by_pattern) {
                const auto& conflict_key = pattern_conflict_key[pat_id];
                const auto& shared = shared_by_pattern[pat_id];
                const auto order_in = [&](const Entities& e) {
                    std::vector<std::pair<std::uint64_t, std::string>> list;
                    for (const auto& k : shared) list.emplace_back(parse<std::uint64_t>(e.at(k).at("position")), k);
                    std::ranges::sort(list);
                    std::vector<std::string> out;
                    for (const auto& [p, k] : list) out.push_back(k);
                    return out;
                };
                const auto ob = order_in(base_), oo = order_in(ours_), ot = order_in(theirs_);
                if (ot != ob && ot != oo && oo != ob && !taken(conflict_key)) {
                    conflict({conflict_key, "position", json_list(ob), json_list(oo), json_list(ot)});
                    continue;
                }
                const bool theirs_changed_shared = (ot != ob && ot != oo);
                const bool has_created = desired_pairs.size() > shared.size();
                if (!theirs_changed_shared && !has_created) continue;
                std::ranges::sort(desired_pairs);
                std::vector<std::uint64_t> desired;
                for (const auto& [p, lid] : desired_pairs) desired.push_back(lid);
                apply_relative_order(
                    desired,
                    [&] {
                        std::vector<std::uint64_t> lanes;
                        if (const auto* pat = find_pattern(current_project(), PatternId{pat_id}))
                            for (const auto& l : pat->lanes) lanes.push_back(l.id.value);
                        return lanes;
                    },
                    [&](std::uint64_t lid, std::size_t pos) {
                        step(conflict_key, "pattern-lanes.reorder",
                             {number("pattern", pat_id), number("lane", lid), number("position", std::uint64_t{pos})});
                    });
            }
        }
    }

    // ADR-105: labels and preset names, which are absent without one, and their marks.
    static bool is_tag(std::string_view name) {
        if (name.starts_with("instrument.")) name.remove_prefix(11);
        return name == "label" || name == "labelOutdated" || name == "preset" || name == "presetOutdated";
    }

    // Three-way merge of one entity's fields; returns the fields whose value ours should take, or nothing when
    // the entity is unchanged by theirs or in conflict.
    std::optional<Fields> merged(const std::string& kind, const std::string& key) {
        const bool instrument_switched =
            kind == "track" && at(theirs_, key, "instrument.type") != at(base_, key, "instrument.type");
        const auto own = mine(key).value_or(key);
        Fields result;
        std::set<std::string> names;
        for (const auto* entities : {&base_, &ours_, &theirs_})
            if (const auto e = entities->find(entities == &ours_ ? own : key); e != entities->end())
                for (const auto& [name, value] : e->second) names.insert(name);
        bool disputed = false;
        for (const auto& name : names) {
            if (name == "position") continue; // Order follows from additions, removals and reordered().
            const auto b = at(base_, key, name), o = at(ours_, own, name), t = at(theirs_, key, name);
            if (t == b || (t == o && !fresh_)) continue;
            if (o != b && !taken(key)) {
                conflict({key, name, b, o, t});
                disputed = true;
                continue;
            }
            if (t) {
                result[name] = *t;
            } else if (kind == "automation" || kind == "control") {
                result[name] = "";
            } else if (kind == "insert" && name.starts_with("state.audio.")) {
                result[name] = "0"; // Asset zero clears a binding.
            } else if (kind == "audioItem" && name.starts_with("takes.")) {
                result[name] = "";
            } else if (instrument_switched &&
                       (name.starts_with("instrument.parameter.") || name.starts_with("instrument.audio.") ||
                        name == "instrument.opaque")) {
                // Switching instrument type replaces the previous instrument's parameter set.
            } else if (is_tag(name)) {
                result[name] = name.ends_with("Outdated") ? "false" : "\"\"";
            } else {
                issue(key, name, "Field cannot be cleared by public operations");
            }
        }
        if (disputed) return std::nullopt;
        return result;
    }

    void entity(const std::string& kind, const std::string& key, bool removals_phase) {
        const auto own = base_.contains(key) ? mine(key) : key;
        const bool in_base = base_.contains(key), in_ours = own && ours_.contains(*own), in_theirs = theirs_.contains(key);
        const bool is_removal = in_base && !in_theirs;
        if (is_removal != removals_phase) return;
        handled_.insert(key);
        if (is_removal) return remove(kind, key, in_ours);
        if (!in_base && in_theirs) {
            // Added identically on both sides. A send also needs its group to be the same one, not two that share an ID.
            const auto group = kind == "send" ? key.substr(key.rfind(':') + 1) : std::string{};
            const bool same_target = group.empty() || mapped("group", group) == parse<std::uint64_t>(group);
            if (in_ours && !fresh_ && same_target && !made_here(key) && ours_.at(key) == theirs_.at(key)) {
                if (kind == "insert" || key.find('/') == std::string::npos) created_.emplace(key, id_of(key)); // One entity, with one ID.
                return;
            }
            // A lane has no ID: both sides wrote points of the same one.
            if (const auto lane = mine(key); (kind == "automation" || kind == "control") && lane && ours_.contains(*lane) && owned(key)) {
                if (const auto fields = merged(kind, key); fields && !fields->empty()) change(kind, key, *fields);
                return;
            }
            return add(kind, key);
        }
        if (!in_theirs || theirs_.at(key) == base_.at(key)) return;
        if (!in_ours) {
            if (!taken(key)) conflict({key, "", std::nullopt, std::nullopt, std::nullopt});
            else add(kind, key); // Restore theirs' entity when explicitly taken.
            return;
        }
        if (const auto fields = merged(kind, key); fields && !fields->empty()) change(kind, key, *fields, fresh_);
    }

    // Whether a step of this plan made the entity of ours with this ID, so that one of theirs with it is another.
    bool made_here(const std::string& key) {
        if (!world_ || !world_->value) return false; // Original is compared as ours had it.
        if (!original_) original_ = index(version_of(ours_raw_, *world_));
        return !original_->contains(key);
    }

    // Whether the channel, insert or source of a lane is the same one in ours.
    bool owned(const std::string& key) const {
        const auto owner = key.substr(0, key.find('/'));
        if (owner != "master" && !mapped(owner)) return false;
        const auto automation = key.find("/automation:");
        if (automation == std::string::npos) return true;
        const auto rest = key.substr(automation + 12);
        const auto slot = rest.substr(0, rest.find(':'));
        return slot == "0" || mapped(owner + "/slot:" + slot).has_value();
    }

    void remove(const std::string& kind, const std::string& key, bool in_ours) {
        if (!in_ours) return; // Removed on both sides.
        if (removed_with_owner(kind, key)) return; // Owner removal handles both deletion and child-edit conflicts.
        if (!fresh_ && ours_.at(*mine(key)) != base_.at(key) && !taken(key)) {
            conflict({key, "", std::nullopt, std::nullopt, std::nullopt});
            return;
        }
        // Removing a container also removes what ours added to or changed in it: that is a conflict too.
        if (const auto content = fresh_ ? std::nullopt : changed_content(key); content && !taken(key)) {
            conflict({key, *content, std::nullopt, json_quote("changed in ours"), std::nullopt});
            return;
        }
        if (kind == "automation") return automation(key);
        if (kind == "control") return control(key);
        if (kind == "insert") {
            const auto channel = channel_of(key);
            const auto slot = mapped(key);
            if (!channel || !slot) return;
            step(key, "inserts.remove", {number("channel", *channel), number("slot", *slot)});
            return;
        }
        if (kind == "send") {
            if (const auto send = send_of(key)) step(key, "routing.remove-send", {number("send", send->id.value)});
            return;
        }
        if (kind == "patternLane") {
            const auto pat = mapped("pattern", base_.at(key).at("pattern"));
            const auto lane = mapped(key);
            if (!pat || !lane) return;
            step(key, "pattern-lanes.remove", {number("pattern", *pat), number("lane", *lane)});
            return;
        }
        const auto id = std::to_string(*mapped(key));
        static const std::map<std::string, std::pair<std::string, std::string>> removals{
            {"asset", {"assets.remove", "asset"}},
            {"tempo", {"tempo.remove-point", "point"}}, {"meter", {"meter.remove-point", "point"}},
            {"marker", {"markers.remove", "marker"}}, {"relation", {"relations.remove", "relation"}}, {"script", {"scripts.remove", "script"}},
            {"group", {"groups.remove", "group"}},
            {"track", {"tracks.remove", "track"}}, {"source", {"sources.remove", "source"}},
            {"note", {"midi.remove-note", "note"}}, {"clip", {"clips.remove", "clip"}},
            {"audioItem", {"audio-regions.remove", "region"}},
            {"pattern", {"patterns.remove", "pattern"}},
            {"patternPlacement", {"pattern-placements.remove", "placement"}}};
        const auto removal = removals.find(kind);
        if (removal == removals.end()) return issue(key, "", "Entity cannot be removed by public operations");
        if (versions_ && waits(kind, *mapped(key))) {
            later_.push_back({prefix_, key, removal->second.first, removal->second.second, id});
            return;
        }
        step(key, removal->second.first, {number(removal->second.second, id)});
    }

    // The first entity of ours inside a container (track, source, group, insert or pattern) that base does not
    // hold as it is.
    std::optional<std::string> changed_content(const std::string& owner) const {
        const auto kind = kind_of(owner);
        const auto differs_from_base = [&](const std::string& key, const Fields& fields) {
            const auto in_base = base_.find(key);
            return in_base == base_.end() || in_base->second != fields;
        };
        if (kind == "insert") {
            const auto prefix = owner.substr(0, owner.find('/')) + "/automation:" + std::to_string(id_of_slot(owner)) + ':';
            for (const auto& [key, fields] : ours_)
                if (key.starts_with(prefix) && differs_from_base(key, fields)) return key;
            return std::nullopt;
        }
        if (kind != "track" && kind != "source" && kind != "group" && kind != "pattern") return std::nullopt;
        const auto id = std::to_string(id_of(owner));
        for (const auto& [key, fields] : ours_) {
            if (key == owner) continue;
            const bool inside =
                key.starts_with(owner + '/') || at(ours_, key, kind) == id ||
                (kind == "track" && kind_of(key) == "track" && at(ours_, key, "parent") == id) ||
                (kind == "group" && kind_of(key) == "track" && at(ours_, key, "output") == id) ||
                (kind == "group" && kind_of(key) == "send" && key.ends_with("/send:" + id)) ||
                ((kind == "track" || kind == "group") && kind_of(key) == "insert" && at(ours_, key, "key") == id) ||
                (kind == "track" && kind_of(key) == "insert" && at(ours_, key, "notes") == id) ||
                (kind == "track" && kind_of(key) == "relation" && (at(ours_, key, "from") == id || at(ours_, key, "to") == id));
            if (inside && differs_from_base(key, fields)) return key;
        }
        return std::nullopt;
    }

    // Theirs added something inside a container that ours removed: a conflict, not a silent drop.
    bool owner_removed_by_ours(const std::string& key, const std::string& owner) {
        if (!base_.contains(owner) || mapped(owner)) return false;
        conflict({key, owner, std::nullopt, std::nullopt, json_quote("added in theirs")});
        return true;
    }

    // True when theirs removed an owning container whose deletion cascades to this entity.
    bool removed_with_owner(const std::string& kind, const std::string& key) const {
        const auto gone = [&](const std::string& owner) { return base_.contains(owner) && !theirs_.contains(owner); };
        if (const auto slash = key.find('/'); slash != std::string::npos) {
            const auto owner = key.substr(0, slash);
            if (gone(owner)) return true;
            if (const auto pos = key.find("/automation:"); pos != std::string::npos) {
                const auto rest = key.substr(pos + 12);
                const auto slot = rest.substr(0, rest.find(':'));
                if (slot != "0" && gone(owner + "/slot:" + slot)) return true;
            }
        }
        if (kind == "note") {
            if (const auto s = at(base_, key, "source"); s && gone("source:" + *s)) return true;
        } else if (kind == "clip" || kind == "audioItem") {
            if (const auto t = at(base_, key, "track"); t && gone("track:" + *t)) return true;
        } else if (kind == "patternLane" || kind == "patternPlacement") {
            if (const auto p = at(base_, key, "pattern"); p && gone("pattern:" + *p)) return true;
        } else if (kind == "track") {
            auto cur = at(base_, key, "parent");
            while (cur && *cur != "0") {
                const auto ancestor = "track:" + *cur;
                if (gone(ancestor)) return true;
                cur = at(base_, ancestor, "parent");
            }
        }
        return false;
    }

    // In pieces that fit in a record.
    void script_source(const std::string& key, std::uint64_t script, const std::string& source) {
        const auto pieces = text_pieces(source, 230);
        step(key, "scripts.set-source", {number("script", script), long_text("source", pieces.empty() ? std::string_view{} : pieces.front())});
        for (std::size_t i = 1; i < pieces.size(); ++i) step(key, "scripts.append-source", {number("script", script), long_text("source", pieces[i])});
    }

    void add(const std::string& kind, const std::string& key) {
        const auto& f = theirs_.at(key);
        const auto get = [&](const char* name) { return f.at(name); };
        if (kind == "asset") {
            issue(key, "", "Audio assets cannot be added without media bytes");
        } else if (kind == "tempo") {
            if (const auto r = step(key, "tempo.add-point", {number("start", get("start")), number("milliBpm", get("milliBpm"))});
                r && !r->created_timing.empty()) {
                created(key, "tempo", r->created_timing.front());
                if (const auto ramp = f.find("ramp"); ramp != f.end() && ramp->second == "true")
                    step(key, "tempo.set-ramp", {number("point", r->created_timing.front()), flag("ramp", ramp->second)});
            }
        } else if (kind == "meter") {
            if (const auto r = step(key, "meter.add-point", {number("start", get("start")), number("numerator", get("numerator")),
                                                             number("denominator", get("denominator"))});
                r && !r->created_timing.empty()) created(key, "meter", r->created_timing.front());
        } else if (kind == "relation") {
            const auto from = mapped("track", get("from")), to = mapped("track", get("to"));
            if (!from || !to) return issue(key, "", "A track of the relation is not in ours");
            if (const auto r = step(key, "relations.add", {text("kind", get("kind")), number("from", *from), number("to", *to),
                                                           text("state", get("state")), text("author", get("author")), text("note", get("note"))});
                r && !r->created.empty()) {
                created(key, "relation", r->created.front());
                // Measured again: the numbers come from the recordings, so they agree.
                if (get("measured") != "null") step(key, "relations.measure", {number("relation", r->created.front())});
            }
        } else if (kind == "script") {
            // Its results are IDs of theirs, which name other things here.
            if (const auto r = step(key, "scripts.add", {text("name", get("name")), long_text("source", {}), long_text("arguments", unquote(get("arguments"))),
                                                         number("seed", get("seed"))});
                r && !r->created.empty()) {
                created(key, "script", r->created.front());
                if (const auto source = unquote(get("source")); !source.empty()) script_source(key, r->created.front(), source);
            }
        } else if (kind == "marker") {
            if (const auto r = step(key, "markers.add", {text("name", get("name")), number("start", get("start")),
                                                         number("length", get("length"))});
                r && !r->created.empty()) created(key, "marker", r->created.front());
        } else if (kind == "group") {
            if (const auto r = step(key, "groups.add", {text("name", get("name"))}); r && !r->created.empty()) {
                created(key, "group", r->created.front());
                if (const auto g = f.find("gain"); g != f.end() && g->second != "0")
                    step(key, "groups.set-gain", {number("group", r->created.front()), number("gain", g->second)});
            }
        } else if (kind == "track") {
            if (const auto r = step(key, "tracks.add", {text("name", get("name"))}); r && !r->created.empty()) {
                created(key, "track", r->created.front());
                // Set only what differs from the track the operation created.
                const auto fresh = index(*r->state.project).at("track:" + std::to_string(r->created.front()));
                Fields rest;
                for (const auto& [name, value] : f)
                    if (name != "position" && (!fresh.contains(name) || fresh.at(name) != value)) rest[name] = value;
                if (!rest.empty()) change(kind, key, rest, true);
            }
        } else if (kind == "insert") {
            const auto owner = key.substr(0, key.find('/'));
            if (owner != "master" && owner_removed_by_ours(key, owner)) return;
            const auto channel = channel_of(key);
            if (!channel) return issue(key, "", "The insert's channel is not in ours");
            const auto r = step(key, "inserts.add", {number("channel", *channel), text("type", get("type")), number("value", get("value"))});
            if (!r || r->created.empty()) return;
            const auto mapped_owner = owner == "master" ? std::string("master")
                                                        : owner.substr(0, owner.find(':')) + ':' + std::to_string(*channel);
            created_insert(key, mapped_owner, r->created.front());
            const auto fresh_key = mapped_owner + "/slot:" + std::to_string(r->created.front());
            const auto fresh_all = index(*r->state.project);
            const auto fresh_it = fresh_all.find(fresh_key);
            Fields rest;
            for (const auto& [name, value] : f) {
                if (name == "position" || name == "type" || name == "value" || name == "state.type" || name == "state.schema")
                    continue;
                if (fresh_it == fresh_all.end() || !fresh_it->second.contains(name) || fresh_it->second.at(name) != value)
                    rest[name] = value;
            }
            if (!rest.empty()) change(kind, key, rest, true);
        } else if (kind == "send") {
            const auto owner = key.substr(0, key.find('/')), group = "group:" + key.substr(key.rfind(':') + 1);
            if (owner_removed_by_ours(key, owner) || owner_removed_by_ours(key, group)) return;
            const auto track = mapped(owner), destination = mapped(group);
            if (!track || !destination) return issue(key, "", "The send's track or group is not in ours");
            // Two versions can both add it, with settings that differ.
            if (send_of(key)) {
                if (!taken(key)) conflict({key, "", std::nullopt, std::nullopt, std::nullopt});
                else change(kind, key, f, true);
                return;
            }
            if (step(key, "routing.add-send", {number("track", *track), number("destination", *destination),
                                               number("gain", get("gain")), flag("pre", get("pre"))}) && get("enabled") == "false")
                change(kind, key, {{"enabled", "false"}}, true);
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
            if (!shorter_.contains(*source) && std::to_string(clip->length.value) != get("length"))
                step(key, "clips.resize", {number("clip", r->created.front()), number("length", get("length"))});
        } else if (kind == "audioItem") {
            const auto track = mapped("track", get("track")), asset = mapped("asset", get("asset"));
            if (owner_removed_by_ours(key, "track:" + get("track")) || owner_removed_by_ours(key, "asset:" + get("asset")))
                return;
            if (!track) return issue(key, "track", "The audio item's track is not in ours");
            if (!asset) return issue(key, "asset", "The audio item's asset is not in ours");
            const auto r = step(key, "audio-regions.add", {number("track", *track), number("asset", *asset),
                                                           number("start", get("start")), number("offset", get("offset")),
                                                           number("frames", get("frames"))});
            if (!r || r->created.empty()) return;
            created(key, "audioItem", r->created.front());
            const auto fresh = index(*r->state.project).at("audioItem:" + std::to_string(r->created.front()));
            Fields rest;
            for (const auto& [name, value] : f) {
                if (name == "track" || name == "asset" || name == "start" || name == "offset" || name == "frames") continue;
                if (!fresh.contains(name) || fresh.at(name) != value) rest[name] = value;
            }
            if (!rest.empty()) change(kind, key, rest, true);
        } else if (kind == "pattern") {
            if (const auto r = step(key, "patterns.add", {text("name", get("name")), number("length", get("length"))});
                r && !r->created.empty()) created(key, "pattern", r->created.front());
        } else if (kind == "patternLane") {
            const auto pat = mapped("pattern", get("pattern"));
            const auto track = mapped("track", get("track"));
            const auto source = mapped("source", get("source"));
            if (owner_removed_by_ours(key, "pattern:" + get("pattern")) ||
                owner_removed_by_ours(key, "track:" + get("track")) ||
                (get("source") != "0" && owner_removed_by_ours(key, "source:" + get("source"))))
                return;
            if (!pat || !track || !source) return issue(key, "", "The pattern lane's pattern, track or source is not in ours");
            if (const auto r = step(key, "pattern-lanes.add", {number("pattern", *pat), number("track", *track),
                                                               text("name", get("name")), number("source", *source)});
                r && !r->created.empty()) created(key, "patternLane", r->created.front());
        } else if (kind == "patternPlacement") {
            const auto pattern = mapped("pattern", get("pattern"));
            if (owner_removed_by_ours(key, "pattern:" + get("pattern"))) return;
            if (!pattern) return issue(key, "pattern", "The placement's pattern is not in ours");
            if (const auto r = step(key, "pattern-placements.add", {number("pattern", *pattern), number("start", get("start"))});
                r && !r->created.empty()) created(key, "patternPlacement", r->created.front());
        } else if (kind == "automation") {
            automation(key);
        } else if (kind == "control") {
            control(key);
        } else {
            issue(key, "", "Entity cannot be added by public operations");
        }
    }

    // Ticks sort as text in the entity, so order them numerically for the operation.
    // One entry per operation, as each takes a bounded number of points.
    static std::vector<std::string> sorted_points(const Fields& fields) {
        std::vector<std::pair<std::int64_t, std::string>> list;
        for (const auto& [name, value] : fields)
            if (name.starts_with("at.")) {
                const auto curve = fields.find("curve." + name.substr(3));
                list.emplace_back(parse<std::int64_t>(std::string_view(name).substr(3)),
                                  curve == fields.end() ? value : value + '~' + curve->second);
            }
        std::ranges::sort(list);
        std::vector<std::string> result{"none"};
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (i && i % 128 == 0) result.emplace_back();
            auto& text = result.back();
            text = (i % 128 ? text + ',' : std::string{}) + std::to_string(list[i].first) + ':' + list[i].second;
        }
        return result;
    }

    // The lane of theirs, or the lane of ours with what theirs changed in it.
    std::vector<std::string> lane_points(const std::string& key, const Fields* changed) const {
        if (!changed) {
            const auto lane = theirs_.find(key);
            return lane == theirs_.end() ? std::vector<std::string>{"none"} : sorted_points(lane->second);
        }
        auto lane = ours_.at(*mine(key));
        for (const auto& [name, value] : *changed) {
            if (!value.empty()) lane[name] = value;
            else lane.erase(name);
        }
        return sorted_points(lane);
    }

    void automation(const std::string& key, const Fields* changed = nullptr) {
        // key: owner/automation:slot:parameter, where owner is track:N, group:N or master.
        const auto owner = key.substr(0, key.find('/'));
        const auto rest = key.substr(key.find("/automation:") + 12);
        const auto slot_str = rest.substr(0, rest.find(':')), parameter = rest.substr(rest.find(':') + 1);
        if (owner != "master" && owner_removed_by_ours(key, owner)) return;
        const auto channel = channel_of(key);
        if (!channel) return issue(key, "", "The lane's channel is not in ours");
        std::uint64_t mapped_slot = 0;
        if (slot_str != "0") {
            const auto slot_key = owner + "/slot:" + slot_str;
            if (owner_removed_by_ours(key, slot_key)) return;
            const auto resolved = mapped(slot_key);
            if (!resolved) return issue(key, "", "The lane's insert is not in ours");
            mapped_slot = *resolved;
        }
        const auto lists = lane_points(key, changed);
        for (const auto& list : lists)
            step(key, &list == &lists.front() ? "automation.set" : "automation.add-points",
                 {number("channel", *channel), number("slot", mapped_slot), text("parameter", record_text(parameter)),
                  {{"points", '"' + list + '"'}, list}});
    }

    void control(const std::string& key, const Fields* changed = nullptr) {
        // key: source:N/control:NAME
        const auto owner = key.substr(0, key.find('/'));
        if (owner_removed_by_ours(key, owner)) return;
        const auto source = mapped(owner);
        if (!source) return issue(key, "", "The lane's source is not in ours");
        const auto name = key.substr(key.find("/control:") + 9);
        const auto lists = lane_points(key, changed);
        for (const auto& list : lists) {
            const std::pair<CombineField, std::string> points{{"points", '"' + list + '"'}, list};
            if (&list == &lists.front()) {
                step(key, "sources.set-control", {number("source", *source), text("control", record_text(name)), points});
                continue;
            }
            const auto first = std::stoll(list), last = std::stoll(list.substr(list.rfind(',') + 1));
            step(key, "sources.replace-control-range", {number("source", *source), text("control", record_text(name)),
                 number("start", static_cast<std::uint64_t>(first)), number("end", static_cast<std::uint64_t>(last + 1)), points});
        }
    }

    // The channel of an insert or automation key in ours: 0 for master, else the track or group ID.
    std::optional<std::uint64_t> channel_of(const std::string& key) const {
        const auto owner = key.substr(0, key.find('/'));
        if (owner == "master") return 0;
        return mapped(owner);
    }

    static const Insert* insert_in(const Project& project, std::uint64_t channel, std::uint64_t slot) {
        const auto* chain = channel ? nullptr : &project.master_inserts;
        for (const auto& track : project.tracks) if (track.id.value == channel) chain = &track.inserts;
        for (const auto& group : project.groups) if (group.id.value == channel) chain = &group.inserts;
        if (!chain) return nullptr;
        const auto insert = std::ranges::find(*chain, SlotId{slot}, &Insert::id);
        return insert == chain->end() ? nullptr : &*insert;
    }
    const Insert* theirs_insert(const std::string& key) const {
        const auto owner = key.substr(0, key.find('/'));
        return insert_in(*theirs_project_, owner == "master" ? 0 : id_of(owner), id_of_slot(key));
    }
    // The device state an entity of theirs holds: a track's instrument or an insert's state.
    const DeviceState* theirs_state(const std::string& key) const {
        if (key.find('/') != std::string::npos) {
            const auto* insert = theirs_insert(key);
            return insert ? &insert->state : nullptr;
        }
        const auto track = std::ranges::find(theirs_project_->tracks, TrackId{id_of(key)}, &Track::id);
        return track == theirs_project_->tracks.end() ? nullptr : &track->instrument;
    }

    const AudioRegion* find_region(const Project& project, std::uint64_t id) const {
        for (const auto& track : project.tracks)
            for (const auto& r : track.regions)
                if (r.id.value == id) return &r;
        return nullptr;
    }

    // Synchronize takes, per-take gains and active take of an audio item in scratch_ to match theirs.
    void sync_audio_takes(const std::string& key, std::uint64_t mapped_id) {
        const auto* target = find_region(*theirs_project_, id_of(key));
        const auto* current = find_region(*scratch_.snapshot().project, mapped_id);
        if (!target || !current) return;
        auto target_all = all_takes(*target);
        for (auto& t : target_all) {
            const auto asset = mapped("asset", std::to_string(t.asset.value));
            if (!asset) {
                issue(key, "takes", "An audio take's asset is not in ours");
                return;
            }
            t.asset = AudioAssetId{*asset};
        }
        const auto same_media = [](const AudioTake& a, const AudioTake& b) {
            return a.asset == b.asset && a.offset == b.offset;
        };
        auto cur_all = all_takes(*current);
        bool prefix_match = cur_all.size() <= target_all.size();
        for (std::size_t i = 0; prefix_match && i < cur_all.size(); ++i)
            prefix_match = same_media(cur_all[i], target_all[i]);
        if (prefix_match) {
            for (std::size_t i = cur_all.size(); i < target_all.size(); ++i)
                step(key, "audio-regions.add-take",
                     {number("region", mapped_id), number("asset", target_all[i].asset.value),
                      number("offset", target_all[i].offset), number("select", std::uint64_t{0})});
        } else {
            // Check if target_all is a subsequence of cur_all (pure removals).
            std::vector<std::size_t> remove_indices;
            std::size_t ti = 0;
            for (std::size_t ci = 0; ci < cur_all.size(); ++ci) {
                if (ti < target_all.size() && same_media(cur_all[ci], target_all[ti])) ++ti;
                else remove_indices.push_back(ci);
            }
            if (ti == target_all.size()) {
                for (auto it = remove_indices.rbegin(); it != remove_indices.rend(); ++it)
                    step(key, "audio-regions.remove-take",
                         {number("region", mapped_id), number("index", std::uint64_t{*it}), number("others", std::uint64_t{0})});
            } else {
                // General fallback: keep 1 placeholder take, append all target takes, then drop the placeholder.
                if (target_all.size() >= max_audio_takes) {
                    issue(key, "takes", "Replacing all takes exceeds the 16-take capacity");
                    return;
                }
                if (cur_all.size() > 1)
                    step(key, "audio-regions.remove-take",
                         {number("region", mapped_id), number("index", std::uint64_t{0}), number("others", std::uint64_t{1})});
                for (const auto& t : target_all)
                    step(key, "audio-regions.add-take",
                         {number("region", mapped_id), number("asset", t.asset.value),
                          number("offset", t.offset), number("select", std::uint64_t{0})});
                step(key, "audio-regions.remove-take",
                     {number("region", mapped_id), number("index", std::uint64_t{0}), number("others", std::uint64_t{0})});
            }
        }
        // Reconcile per-take gain and active take index.
        current = find_region(*scratch_.snapshot().project, mapped_id);
        if (!current) return;
        cur_all = all_takes(*current);
        std::uint32_t active = current->take;
        for (std::size_t i = 0; i < cur_all.size() && i < target_all.size(); ++i) {
            if (cur_all[i].gain != target_all[i].gain) {
                if (active != i) {
                    step(key, "audio-regions.select-take", {number("region", mapped_id), number("index", std::uint64_t{i})});
                    active = static_cast<std::uint32_t>(i);
                }
                step(key, "audio-regions.set-take-gain", {number("region", mapped_id), number("gain", target_all[i].gain)});
            }
        }
        if (active != target->take)
            step(key, "audio-regions.select-take", {number("region", mapped_id), number("index", std::uint64_t{target->take})});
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

    // The send of the scratch project that an entity key of ours or theirs names by its group.
    const Send* send_of(const std::string& key) const {
        const auto track = mapped(key.substr(0, key.find('/')));
        const auto group = mapped("group", key.substr(key.rfind(':') + 1));
        if (!track || !group) return nullptr;
        const auto& tracks = scratch_.snapshot().project->tracks; // The session keeps the project alive.
        const auto found = std::ranges::find(tracks, TrackId{*track}, &Track::id);
        return found == tracks.end() ? nullptr : find_send(*found, GroupId{*group});
    }

    void change_send(const std::string& key, const Fields& fields) {
        const auto* send = send_of(key);
        if (!send) return issue(key, "", "The send is not in ours");
        const auto id = send->id.value;
        for (const auto& [name, value] : fields) {
            if (name == "gain") step(key, "routing.set-send-gain", {number("send", id), number("gain", value)});
            else if (name == "pre") step(key, "routing.set-send-pre", {number("send", id), flag("pre", value)});
            else if (name == "enabled") step(key, "routing.set-send-enabled", {number("send", id), flag("enabled", value)});
            else issue(key, name, "Unrecognized send field");
        }
    }

    // Writes the label of theirs once the settings are merged. It stays current only when the device now has the settings
    // that theirs described.
    void set_label(const std::string& key, const Fields& fields, const std::string& prefix, const DeviceTags& now, const SettingsMark& settings,
                   const DeviceTags& theirs, const SettingsMark& described, std::string operation, std::vector<std::pair<CombineField, std::string>> target) {
        const bool written = fields.contains(prefix + "label") || fields.contains(prefix + "type"), confirmed = fields.contains(prefix + "labelOutdated");
        const bool current = theirs.label.mark == described && described == settings;
        if ((written && now.label.text != theirs.label.text) || ((written || confirmed) && current && now.label.mark != settings)) {
            target.push_back(text("label", json_quote(theirs.label.text)));
            target.push_back(flag("outdated", current || theirs.label.text.empty() ? "false" : "true"));
            step(key, std::move(operation), std::move(target));
        }
        if (fields.contains(prefix + "preset") && now.preset.text != theirs.preset.text)
            issue(key, prefix + "preset", "The name of the last preset changes only when a preset is applied");
    }

    void change(const std::string& kind, const std::string& key, const Fields& fields, bool fresh = false) {
        enter(); // What follows also reads the project that the steps change.
        if (kind == "send") return change_send(key, fields);
        if (kind == "automation") return automation(key, &fields);
        if (kind == "control") return control(key, &fields);
        const auto id = mapped(key);
        if (!id) return issue(key, "", "The entity is not in ours");
        const auto value = [&](const std::string& name) {
            if (const auto f = fields.find(name); f != fields.end()) return f->second;
            return fresh ? theirs_.at(key).at(name) : *at(ours_, key, name);
        };
        std::set<std::string> left;
        for (const auto& [name, v] : fields) left.insert(name);
        std::erase_if(left, is_tag);
        const auto use = [&](std::initializer_list<const char*> names) {
            bool any = false;
            for (const auto* name : names) any = left.erase(name) > 0 || any;
            return any;
        };
        if (kind == "project") {
            if (use({"masterGain"})) step(key, "master.set-gain", {number("gain", value("masterGain"))});
            if (use({"masterEffectsBypass"}))
                step(key, "inserts.bypass-all", {number("channel", std::uint64_t{0}), flag("bypass", value("masterEffectsBypass"))});
            if (use({"name"})) issue(key, "name", "Project name cannot be changed by a transaction");
        } else if (kind == "asset") {
            if (use({"name"})) step(key, "assets.rename", {number("asset", *id), text("name", value("name"))});
            if (use({"tempo"})) {
                const auto tempo = unquote(value("tempo")); // milliBpm:firstBeat:beatsPerBar, or none
                const auto first = tempo.find(':'), last = tempo.rfind(':');
                if (first == std::string::npos) step(key, "assets.clear-tempo", {number("asset", *id)});
                else step(key, "assets.set-tempo", {number("asset", *id), number("milliBpm", tempo.substr(0, first)),
                                                    number("firstBeat", tempo.substr(first + 1, last - first - 1)),
                                                    number("beatsPerBar", tempo.substr(last + 1))});
            }
        } else if (kind == "tempo") {
            if (use({"milliBpm"})) step(key, "tempo.edit-point", {number("point", *id), number("milliBpm", value("milliBpm"))});
            if (use({"start"})) step(key, "tempo.move-point", {number("point", *id), number("start", value("start"))});
            if (use({"ramp"})) step(key, "tempo.set-ramp", {number("point", *id), flag("ramp", value("ramp"))});
        } else if (kind == "meter") {
            if (use({"numerator", "denominator"}))
                step(key, "meter.edit-point", {number("point", *id), number("numerator", value("numerator")),
                                               number("denominator", value("denominator"))});
            if (use({"start"})) step(key, "meter.move-point", {number("point", *id), number("start", value("start"))});
        } else if (kind == "relation") {
            if (use({"state"})) step(key, "relations.set-state", {number("relation", *id), text("state", value("state"))});
            if (use({"measured"}) && value("measured") != "null") step(key, "relations.measure", {number("relation", *id)});
            if (use({"note"})) step(key, "relations.set-note", {number("relation", *id), text("note", value("note"))});
        } else if (kind == "script") {
            if (use({"name"})) step(key, "scripts.rename", {number("script", *id), text("name", value("name"))});
            if (use({"source"})) script_source(key, *id, unquote(value("source")));
            if (use({"arguments", "seed"}))
                step(key, "scripts.set-arguments", {number("script", *id), long_text("arguments", unquote(value("arguments"))), number("seed", value("seed"))});
            use({"runtime", "results"}); // The first follows the source, and the second names IDs of theirs.
        } else if (kind == "marker") {
            if (use({"name"})) step(key, "markers.rename", {number("marker", *id), text("name", value("name"))});
            if (use({"start"})) step(key, "markers.move", {number("marker", *id), number("start", value("start"))});
            if (use({"length"})) step(key, "markers.resize", {number("marker", *id), number("length", value("length"))});
        } else if (kind == "group") {
            if (use({"gain"})) step(key, "groups.set-gain", {number("group", *id), number("gain", value("gain"))});
            if (use({"effectsBypass"}))
                step(key, "inserts.bypass-all", {number("channel", *id), flag("bypass", value("effectsBypass"))});
            if (use({"name"})) issue(key, "name", "Group rename has no public operation");
        } else if (kind == "track") {
            if (use({"name"})) step(key, "tracks.rename", {number("track", *id), text("name", value("name"))});
            if (use({"gain"})) step(key, "tracks.set-gain", {number("track", *id), number("gain", value("gain"))});
            if (use({"pan"})) step(key, "tracks.set-pan", {number("track", *id), number("pan", value("pan"))});
            if (use({"mute"})) step(key, "tracks.set-mute", {number("track", *id), flag("mute", value("mute"))});
            if (use({"midiOutput", "midiOutputName", "midiOutputChannel", "bankMsb", "bankLsb", "program"}))
                step(key, "tracks.set-midi-output", {number("track", *id),
                    text("midiOutput", value("midiOutput")),
                    text("midiOutputName", value("midiOutputName")),
                    number("midiOutputChannel", value("midiOutputChannel")),
                    number("bankMsb", value("bankMsb")),
                    number("bankLsb", value("bankLsb")),
                    number("program", value("program"))});
            if (use({"midiInput", "midiName", "midiChannel"}))
                step(key, "tracks.set-midi-input", {number("track", *id), text("midiInput", value("midiInput")),
                    text("midiName", value("midiName")), number("midiChannel", value("midiChannel"))});
            if (use({"role"})) step(key, "tracks.set-role", {number("track", *id), text("role", value("role"))});
            if (use({"inverted"})) step(key, "tracks.set-polarity", {number("track", *id), flag("inverted", value("inverted"))});
            if (use({"input", "inputChannels", "armed", "monitor"}))
                step(key, "tracks.set-input", {number("track", *id), number("input", value("input")), number("channels", value("inputChannels")),
                                               flag("armed", value("armed")), flag("monitor", value("monitor"))});
            if (use({"effectsBypass"}))
                step(key, "inserts.bypass-all", {number("channel", *id), flag("bypass", value("effectsBypass"))});
            bool use_output = false;
            if (use({"parent"})) {
                const auto parent = mapped("track", value("parent"));
                if (parent) {
                    step(key, "tracks.set-parent", {number("track", *id), number("parent", *parent)});
                    // Moving a track can change its output (ADR-091), so the one theirs chose is written after it.
                    if (theirs_.contains(key)) use_output = true;
                }
                else issue(key, "parent", "The parent track is not in ours");
            }
            if (use({"output"}) || use_output) {
                const auto output = value("output");
                const auto target = theirs_.contains("track:" + output) || ours_.contains("track:" + output) ? mapped("track", output) : mapped("group", output);
                const auto now = scratch_.snapshot().project;
                const auto live = std::ranges::find(now->tracks, TrackId{*id}, &Track::id);
                if (!target) issue(key, "output", "The output is not in ours");
                else if (!use_output || live->output.value != *target)
                    step(key, "routing.output", {number("track", *id), number("destination", *target)});
            }
            if (use({"instrument.type"})) {
                left.erase("instrument.schema");
                // ADR-048: the reserved audio-only type is no provider, so it has its own operation.
                if (const auto r = value("instrument.type") == record_text(std::string(audio_only_type))
                                       ? step(key, "devices.remove-instrument", {number("track", *id)})
                                       : step(key, "devices.assign-instrument", {number("track", *id), text("type", value("instrument.type"))})) {
                    const auto fresh_track = index(*r->state.project).at("track:" + std::to_string(*id));
                    Fields new_params;
                    for (const auto& [name, val] : theirs_.at(key)) {
                        if (name.starts_with("instrument.parameter.")) {
                            left.erase(name);
                            if (!fresh_track.contains(name) || fresh_track.at(name) != val) new_params[name] = val;
                        } else if (name.starts_with("instrument.audio.")) {
                            left.erase(name);
                            if (!fresh_track.contains(name) || fresh_track.at(name) != val) {
                                const auto binding = name.substr(17);
                                if (const auto asset = mapped("asset", val))
                                    step(key, "devices.bind-audio",
                                         {number("track", *id), text("binding", record_text(binding)), number("asset", *asset)});
                                else issue(key, name, "The bound audio asset is not in ours");
                            }
                        }
                    }
                    std::set<std::string> dummy;
                    parameters(key, new_params, dummy, "instrument.parameter.",
                               [&](const std::string& parameter, const std::string& encoded) {
                                   step(key, "devices.set-parameter",
                                        {number("track", *id), text("parameter", record_text(parameter)),
                                         {{"value", record_text(encoded)}, record_text(encoded)}});
                               });
                }
            } else {
                parameters(key, fields, left, "instrument.parameter.",
                           [&](const std::string& parameter, const std::string& encoded) {
                               step(key, "devices.set-parameter",
                                    {number("track", *id), text("parameter", record_text(parameter)),
                                     {{"value", record_text(encoded)}, record_text(encoded)}});
                           });
                for (const auto& [name, val] : fields) {
                    if (!name.starts_with("instrument.audio.")) continue;
                    left.erase(name);
                    const auto binding = name.substr(17);
                    if (const auto asset = mapped("asset", val))
                        step(key, "devices.bind-audio",
                             {number("track", *id), text("binding", record_text(binding)), number("asset", *asset)});
                    else issue(key, name, "The bound audio asset is not in ours");
                }
            }
            if (use({"instrument.opaque"})) issue(key, "instrument.opaque", "Opaque plug-in state cannot be written by a transaction");
            const auto now = scratch_.snapshot().project;
            const auto live = std::ranges::find(now->tracks, TrackId{*id}, &Track::id);
            const auto described = std::ranges::find(theirs_project_->tracks, TrackId{id_of(key)}, &Track::id);
            if (live != now->tracks.end() && described != theirs_project_->tracks.end())
                set_label(key, fields, "instrument.", live->instrument_tags, settings_mark(live->instrument), described->instrument_tags,
                          settings_mark(described->instrument), "devices.set-label", {number("track", *id)});
        } else if (kind == "insert") {
            const auto channel = channel_of(key);
            if (!channel) return issue(key, "", "The insert's channel is not in ours");
            if (use({"value"}))
                step(key, "inserts.set", {number("channel", *channel), number("slot", *id), number("value", value("value"))});
            if (use({"bypass"}))
                step(key, "inserts.bypass", {number("channel", *channel), number("slot", *id), flag("bypass", value("bypass"))});
            if (use({"key", "keyPre"})) {
                const auto source = value("key");
                const auto from = theirs_.contains("group:" + source) ? mapped("group", source) : mapped("track", source);
                if (from) step(key, "inserts.set-key", {number("channel", *channel), number("slot", *id), number("source", *from),
                                                        flag("pre", value("keyPre"))});
                else issue(key, "key", "The key channel is not in ours");
            }
            if (use({"notes"})) {
                if (const auto from = mapped("track", value("notes")))
                    step(key, "inserts.set-notes", {number("channel", *channel), number("slot", *id), number("source", *from)});
                else issue(key, "notes", "The track with the notes is not in ours");
            }
            parameters(key, fields, left, "state.parameter.", [&](const std::string& parameter, const std::string& encoded) {
                step(key, "inserts.set-parameter", {number("channel", *channel), number("slot", *id),
                                                    text("parameter", record_text(parameter)),
                                                    {{"value", record_text(encoded)}, record_text(encoded)}});
            });
            for (const auto& [name, val] : fields) {
                if (!name.starts_with("state.audio.")) continue;
                left.erase(name);
                if (const auto asset = mapped("asset", val))
                    step(key, "inserts.bind-audio", {number("channel", *channel), number("slot", *id),
                                                     text("binding", record_text(name.substr(12))), number("asset", *asset)});
                else issue(key, name, "The bound audio asset is not in ours");
            }
            if (use({"state.opaque"})) issue(key, "state.opaque", "Opaque plug-in state cannot be written by a transaction");
            const auto now = scratch_.snapshot().project;
            const auto* live = insert_in(*now, *channel, *id);
            const auto* described = theirs_insert(key);
            if (live && described)
                set_label(key, fields, "", live->tags, settings_mark(live->state, live->value), described->tags,
                          settings_mark(described->state, described->value), "inserts.set-label", {number("channel", *channel), number("slot", *id)});
        } else if (kind == "source") {
            if (use({"name"})) step(key, "sources.rename", {number("source", *id), text("name", value("name"))});
            if (use({"length"})) {
                const auto* cur = find_source(*scratch_.snapshot().project, SourceId{*id});
                if (cur && cur->length.value > parse<std::int64_t>(value("length")) && !cur->notes.empty()) shorter_[*id] = {key, value("length")};
                else if (!cur || std::to_string(cur->length.value) != value("length"))
                    step(key, "sources.resize", {number("source", *id), number("length", value("length"))});
            }
        } else if (kind == "note") {
            if (use({"source"})) {
                use({"start", "duration", "pitch", "velocity"});
                const auto source = mapped("source", value("source"));
                if (!source) return issue(key, "source", "The note's source is not in ours");
                if (!step(key, "midi.remove-note", {number("note", *id)})) return;
                if (const auto r = step(key, "sources.add-note", {number("source", *source), number("start", value("start")), number("duration", value("duration")),
                                                                   number("pitch", value("pitch")), number("velocity", value("velocity"))});
                    r && !r->created.empty()) created(key, "note", r->created.front());
            }
            if (use({"start", "duration", "pitch", "velocity"}))
                step(key, "midi.edit-note", {number("note", *id), number("start", value("start")), number("duration", value("duration")),
                                             number("pitch", value("pitch")), number("velocity", value("velocity"))});
        } else if (kind == "clip") {
            if (use({"track", "start"})) {
                const auto track = mapped("track", value("track"));
                if (track) step(key, "clips.move", {number("clip", *id), number("track", *track), number("start", value("start"))});
                else issue(key, "track", "The clip's track is not in ours");
            }
            // The length is that of the source, and a clip that shares one cannot change it alone.
            const bool resized = use({"length"});
            if (use({"source"})) {
                const auto source = mapped("source", value("source"));
                if (source) step(key, "clips.rebind-source", {number("clip", *id), number("source", *source)});
                else issue(key, "source", "The clip's source is not in ours");
            }
            const auto live = scratch_.snapshot().project;
            for (const auto& track : live->tracks)
                if (const auto clip = std::ranges::find(track.clips, ClipId{*id}, &MidiClip::id);
                    resized && clip != track.clips.end() && !shorter_.contains(clip->source.value) && std::to_string(clip->length.value) != value("length"))
                    step(key, "clips.resize", {number("clip", *id), number("length", value("length"))});
            if (use({"name"})) step(key, "clips.rename", {number("clip", *id), text("name", value("name"))});
        } else if (kind == "audioItem") {
            bool any_takes = false;
            for (auto it = left.begin(); it != left.end();) {
                if (*it == "take" || *it == "takeGain" || *it == "asset" || it->starts_with("takes.")) {
                    any_takes = true;
                    it = left.erase(it);
                } else {
                    ++it;
                }
            }
            const bool only_take_gain = any_takes && fields.contains("takeGain") && !fields.contains("take") &&
                                        !fields.contains("asset") &&
                                        std::ranges::none_of(fields, [](const auto& p) { return p.first.starts_with("takes."); });
            if (only_take_gain) {
                step(key, "audio-regions.set-take-gain", {number("region", *id), number("gain", value("takeGain"))});
            } else if (any_takes) {
                sync_audio_takes(key, *id);
                // If offset only changed because select-take switched takes, do not also trim.
                if (const auto* cur = find_region(*scratch_.snapshot().project, *id);
                    cur && left.contains("offset") && std::to_string(cur->offset) == value("offset")) {
                    left.erase("offset");
                }
            }
            // The edits below move a snap point with its sound, so it is put in place last.
            const bool snap_changed = use({"snap"});
            if (const auto* cur = find_region(*scratch_.snapshot().project, *id); cur && cur->snap)
                step(key, "audio-regions.set-snap", {number("region", *id), number("snap", "0")});
            const bool track_changed = use({"track"});
            const bool trim_changed = use({"offset", "frames"});
            const bool start_changed = use({"start"});
            if (track_changed || (start_changed && !trim_changed)) {
                const auto track = mapped("track", value("track"));
                if (track)
                    step(key, "audio-regions.move",
                         {number("region", *id), number("track", *track), number("start", value("start"))});
                else issue(key, "track", "The audio item's track is not in ours");
            }
            const bool time_changed = use({"stretch", "pitch"});
            if (time_changed)
                step(key, "audio-regions.set-time-pitch",
                     {number("region", *id), number("stretch", value("stretch")), number("pitch", value("pitch"))});
            if (trim_changed) {
                step(key, "audio-regions.trim",
                     {number("region", *id), number("start", value("start")), number("offset", value("offset")),
                      number("frames", value("frames"))});
            }
            if (use({"fadeIn", "fadeOut"})) {
                step(key, "audio-regions.set-fades",
                     {number("region", *id), number("fadeIn", value("fadeIn")), number("fadeOut", value("fadeOut"))});
            } else if (trim_changed || time_changed) {
                if (const auto* cur = find_region(*scratch_.snapshot().project, *id)) {
                    const auto want_in = value("fadeIn"), want_out = value("fadeOut");
                    if (std::to_string(cur->fade_in) != want_in || std::to_string(cur->fade_out) != want_out)
                        step(key, "audio-regions.set-fades",
                             {number("region", *id), number("fadeIn", want_in), number("fadeOut", want_out)});
                }
            }
            if (use({"gain", "muted", "reversed", "colour"}))
                step(key, "audio-regions.set-properties",
                     {number("region", *id), number("gain", value("gain")), flag("muted", value("muted")),
                      flag("reversed", value("reversed")), number("colour", value("colour"))});
            if (use({"group"}))
                step(key, "audio-regions.set-group", {number("region", *id), number("group", value("group"))});
            if (const auto* cur = find_region(*scratch_.snapshot().project, *id);
                cur && (snap_changed || value("snap") != "0") && std::to_string(cur->snap) != value("snap"))
                step(key, "audio-regions.set-snap", {number("region", *id), number("snap", value("snap"))});
        } else if (kind == "pattern") {
            if (use({"name"})) step(key, "patterns.rename", {number("pattern", *id), text("name", value("name"))});
            if (use({"length"})) step(key, "patterns.resize", {number("pattern", *id), number("length", value("length"))});
        } else if (kind == "patternLane") {
            const auto pat = mapped("pattern", value("pattern"));
            if (!pat) return issue(key, "pattern", "The pattern lane's pattern is not in ours");
            if (use({"name"}))
                step(key, "pattern-lanes.rename",
                     {number("pattern", *pat), number("lane", *id), text("name", value("name"))});
            if (use({"track"})) {
                const auto track = mapped("track", value("track"));
                if (track)
                    step(key, "pattern-lanes.bind-track",
                         {number("pattern", *pat), number("lane", *id), number("track", *track)});
                else issue(key, "track", "The pattern lane's track is not in ours");
            }
            if (use({"source"})) issue(key, "source", "Pattern lane source cannot be rebound by a public operation");
        } else if (kind == "patternPlacement") {
            if (use({"pattern"})) {
                use({"start"});
                const auto pattern = mapped("pattern", value("pattern"));
                if (!pattern) return issue(key, "pattern", "The placement's pattern is not in ours");
                if (!step(key, "pattern-placements.remove", {number("placement", *id)})) return;
                if (const auto r = step(key, "pattern-placements.add", {number("pattern", *pattern), number("start", value("start"))});
                    r && !r->created.empty()) created(key, "patternPlacement", r->created.front());
            }
            if (use({"start"})) step(key, "pattern-placements.move", {number("placement", *id), number("start", value("start"))});
        }
        for (const auto& name : left) issue(key, name, "Field has no public mutation operation");
    }

    Entities base_, ours_, theirs_;
    const Project &base_raw_, &ours_raw_, &theirs_raw_;
    const DeviceCatalog& devices_;
    const Project* theirs_project_{};
    bool versions_{};
    std::optional<VariantId> world_{VariantId{}}; // The version that plays where the project has it when steps run.
    bool fresh_{};                                // Ours has nothing of its own in the version, so theirs decides.
    bool places_only_{};
    std::string prefix_;                          // Of the version, for the entities inside it.
    std::set<std::string> foreign_;               // What theirs added to Original.
    struct Removal { std::string prefix, key, operation, field, id; };
    std::optional<Entities> original_;            // Of the version, before any step.
    std::map<std::uint64_t, std::pair<std::string, std::string>> shorter_; // Sources to shorten once their notes have left.
    std::vector<Removal> later_;                  // Of what other versions can still use.
    std::set<std::string> take_, used_, handled_;
    std::map<std::string, std::uint64_t> created_;
    Session scratch_;
    CombinePlan plan_;
};

void write_optional(std::ostream& out, const std::optional<std::string>& value) { out << value.value_or("null"); }

} // namespace

CombinePlan combine_projects(const Project& base, const Project& ours, const Project& theirs,
                             std::span<const std::string> take, const DeviceCatalog& devices, const MediaServices& media) {
    if (take.size() > combine_max_take) throw Error(ErrorCode::limit, "Too many entities to take");
    return Planner(base, ours, theirs, take, devices, media).run();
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
    std::size_t next = 0;
    do {
        std::string batch = "KJ-EDIT 1\n";
        const auto first = next;
        for (std::size_t measured = 0; next < std::min(plan.steps.size(), first + max_batch); ++next) {
            if (plan.steps[next].operation == "relations.measure" && ++measured > max_measurements) break;
            batch += plan.steps[next].record + '\n';
        }
        out << (first ? "," : "") << json_quote(batch);
    } while (next < plan.steps.size());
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
    out << "],\"unusedTake\":" << json_list(plan.unused_take) << '}';
}

} // namespace kj
