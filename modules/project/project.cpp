#include <kj/project.hpp>
#include <kj/project_diff.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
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

Project::Project(std::string project_name, unsigned initial_tempo, std::uint64_t next_entity,
                 std::vector<Track> project_tracks, std::vector<MidiSource> project_sources,
                 std::uint64_t next_source)
    : name(std::move(project_name)), next_id(next_entity), tracks(std::move(project_tracks)),
      sources(std::move(project_sources)), next_source_id(next_source) {
    tempos.front().milli_bpm = initial_tempo;
}

bool any_solo(const Project& project) noexcept {
    return std::ranges::any_of(project.tracks, [](const Track& track) { return track.mix.solo; });
}

Project without_solo(Project project) {
    for (auto& track : project.tracks) track.mix.solo = false;
    return project;
}

void carry_solo(Project& to, const Project& from) {
    for (auto& track : to.tracks)
        if (const auto found = std::ranges::find(from.tracks, track.id, &Track::id); found != from.tracks.end())
            track.mix.solo = found->mix.solo;
}

namespace {
class Fingerprint {
public:
    void add(std::uint8_t byte) { hash_ = (hash_ ^ byte) * 1099511628211ULL; }
    void add(std::string_view text) {
        for (const auto c : text) add(static_cast<std::uint8_t>(c));
        add(std::uint8_t{0}); // Between two texts.
    }
    std::uint64_t value() const { return hash_ ? hash_ : 1; }
private:
    std::uint64_t hash_{14695981039346656037ULL};
};
} // namespace

std::uint64_t hidden_mark(const DeviceBlob& blob) {
    Fingerprint print;
    for (const auto byte : blob.view()) print.add(byte);
    return print.value();
}

SettingsMark settings_mark(const DeviceState& state, int value) {
    Fingerprint print;
    print.add(std::to_string(value));
    for (const auto& parameter : state.parameters) {
        print.add(parameter.id);
        print.add(encode_parameter(parameter.value));
    }
    for (const auto& binding : state.audio_bindings) {
        print.add(binding.id);
        print.add(std::to_string(binding.asset.value));
    }
    return {print.value(), hidden_mark(state.opaque)};
}

void carry_tags(DeviceTags& tags, SettingsMark before, SettingsMark after) {
    for (auto* tag : {&tags.label, &tags.preset})
        if (!tag->text.empty() && tag->mark == before) tag->mark = after;
}

bool same_music(const Project& a, const Project& b) {
    const auto solo = [](const Track& track) { return track.mix.solo; };
    // Copies only when the switches differ, which is rare and never happens while editing notes.
    if (std::ranges::equal(a.tracks, b.tracks, {}, solo, solo)) return a == b;
    if (a.tracks.size() != b.tracks.size()) return false;
    return without_solo(a) == without_solo(b);
}

const MidiSource* find_source(const Project& project, SourceId id) { return locate_source(project, id); }
MidiSource* find_source(Project& project, SourceId id) { return locate_source(project, id); }

const AudioAsset* find_asset(const Project& project, AudioAssetId id) {
    const auto found = std::ranges::lower_bound(project.assets, id, {}, &AudioAsset::id);
    return found == project.assets.end() || found->id != id ? nullptr : &*found;
}

const AudioRegion* find_region(const Project& project, AudioRegionId id, const Track** owner) {
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions)
            if (region.id == id) {
                if (owner) *owner = &track;
                return &region;
            }
    return nullptr;
}

AudioLevels measure_levels(const AudioAssetContent& content, std::uint64_t offset, std::uint64_t frames) {
    AudioLevels levels;
    double energy = 0;
    const auto channels = content.metadata().channels;
    for (unsigned channel = 0; channel < channels; ++channel) {
        const auto summary = content.summarize(channel, offset, offset + frames);
        levels.channels.push_back(summary);
        levels.peak = std::max({levels.peak, std::abs(summary.low), std::abs(summary.high)});
        energy += static_cast<double>(summary.rms) * summary.rms;
    }
    if (channels) levels.rms = static_cast<float>(std::sqrt(energy / channels));
    return levels;
}

std::vector<ResolvedAudioAsset> resolve_device_audio(const Project& project, const InstrumentProvider& provider,
                                                     const DeviceState& state) {
    std::vector<ResolvedAudioAsset> resources;
    for (const auto& descriptor : provider.audio_bindings) {
        const auto id = bound_audio_asset(state, descriptor.id);
        if (id.value == 0 && !descriptor.required) continue;
        const auto* asset = find_asset(project, id);
        if (!asset || !asset->content || asset->metadata.channels > descriptor.max_channels)
            throw Error(ErrorCode::missing, "Assign or restore audio for " + std::string(descriptor.label));
        resources.push_back({descriptor.id, asset->metadata.rate, asset->metadata.channels, asset->content->resident_samples(),
                             asset->content});
    }
    return resources;
}

std::vector<ResolvedAudioAsset> available_device_audio(const Project& project, const InstrumentProvider& provider,
                                                       const DeviceState& state) {
    std::vector<ResolvedAudioAsset> resources;
    for (const auto& descriptor : provider.audio_bindings) {
        const auto* asset = find_asset(project, bound_audio_asset(state, descriptor.id));
        if (!asset || !asset->content || asset->metadata.channels > descriptor.max_channels) continue;
        try {
            resources.push_back({descriptor.id, asset->metadata.rate, asset->metadata.channels, asset->content->resident_samples(), asset->content});
        } catch (const Error&) {} // Too long to hold in memory, so it is not available to a device.
    }
    return resources;
}

int normalization_take_gain(float peak, int target) noexcept {
    if (!(peak > 0)) return 0;
    const auto gain = static_cast<int>(std::lround(target - 2000.0 * std::log10(static_cast<double>(peak))));
    return std::clamp(gain, silent_gain + 1, max_take_gain);
}

const Send* find_send(const Track& track, GroupId destination) noexcept {
    const auto found = std::ranges::find(track.sends, destination, &Send::destination);
    return found == track.sends.end() ? nullptr : &*found;
}

const KeptAudio* find_kept_audio(const Project& project, VariantId variant) noexcept {
    const auto found = std::ranges::find(project.kept_audio, variant, &KeptAudio::variant);
    return found == project.kept_audio.end() ? nullptr : &*found;
}

bool uses_audio_asset(const Project& project, AudioAssetId id) noexcept {
    const auto bound = [id](const DeviceState& state) {
        return std::ranges::find(state.audio_bindings, id, &DeviceAudioBinding::asset) != state.audio_bindings.end();
    };
    const auto chain = [&](const std::vector<Insert>& inserts) {
        return std::ranges::any_of(inserts, [&](const Insert& insert) { return bound(insert.state); });
    };
    return std::ranges::find(project.kept_audio, id, &KeptAudio::asset) != project.kept_audio.end() ||
           std::ranges::any_of(project.sounds, [&](const SoundPart& sound) {
               return std::ranges::any_of(sound.versions, [&](const SoundVersion& version) {
                   return std::ranges::binary_search(version.content.facts().assets, id.value); });
           }) || std::ranges::any_of(project.parts, [&](const Part& part) {
               return std::ranges::any_of(part.versions, [&](const PartVersion& version) {
                   return std::ranges::find(version.content.regions, id, &AudioRegion::asset) != version.content.regions.end(); });
           }) || chain(project.master_inserts) || std::ranges::any_of(project.groups, [&](const Group& group) { return chain(group.inserts); }) ||
           std::ranges::any_of(project.tracks, [&](const Track& track) {
               return std::ranges::find(track.regions, id, &AudioRegion::asset) != track.regions.end() || bound(track.instrument) || chain(track.inserts);
           });
}

std::string control_name(unsigned control) {
    return control == control_pitch_bend ? "pitch-bend" : control == control_pressure ? "pressure" : "cc" + std::to_string(control);
}

std::optional<int> control_rest(unsigned control) noexcept {
    if (control == 11) return 127;
    if (control == control_pitch_bend || control == control_pressure || control == 1 || (control >= 64 && control <= 69)) return 0;
    return {};
}

std::optional<unsigned> decode_control(std::string_view name) noexcept {
    if (name == "pitch-bend") return control_pitch_bend;
    if (name == "pressure") return control_pressure;
    if (!name.starts_with("cc")) return {};
    name.remove_prefix(2);
    unsigned number{};
    const auto parsed = std::from_chars(name.data(), name.data() + name.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != name.data() + name.size() || number > max_controller ||
        (name.size() > 1 && name.front() == '0')) return {};
    return number;
}

const MidiSource& source_of(const Project& project, const MidiClip& clip) {
    if (const auto* source = find_source(project, clip.source)) return *source;
    throw Error(ErrorCode::missing, "MIDI placement references a missing source");
}

std::size_t source_uses(const Project& project, SourceId id) {
    std::size_t uses = 0;
    for (const auto& track : project.tracks)
        uses += static_cast<std::size_t>(std::ranges::count(track.clips, id, &MidiClip::source));
    for (const auto& pattern : project.patterns)
        uses += static_cast<std::size_t>(std::ranges::count(pattern.lanes, id, &PatternLane::source));
    for (const auto& part : project.parts)
        for (const auto& version : part.versions)
            if (!std::ranges::binary_search(version.content.sources, id, {}, &MidiSource::id))
                uses += static_cast<std::size_t>(std::ranges::count(version.content.clips, id, &MidiClip::source));
    return uses;
}

Tick region_end(const Project& project, const AudioRegion& region) {
    const auto* asset = find_asset(project, region.asset);
    if (!asset || asset->metadata.rate == 0) return region.start;
    const TempoIndex clock(project.tempos, asset->metadata.rate);
    const auto end = clock.frame(region.start).value + played_frames(region);
    auto tick = clock.tick({end});
    if (clock.frame(tick).value < end && tick.value < max_tick) ++tick.value;
    return tick;
}

Tick region_anchor(const Project& project, const AudioRegion& region) {
    const auto* asset = find_asset(project, region.asset);
    if (!region.snap || !asset || asset->metadata.rate == 0) return region.start;
    const TempoIndex clock(project.tempos, asset->metadata.rate);
    const auto frame = clock.frame(region.start).value + played_frames(region.snap, region.stretch);
    const auto tick = clock.tick({frame});
    if (tick.value >= max_tick) return tick;
    return clock.frame({tick.value + 1}).value - frame < frame - clock.frame(tick).value ? Tick{tick.value + 1} : tick;
}

Tick start_for_anchor(const Project& project, const AudioRegion& region, Tick at) {
    const auto* asset = find_asset(project, region.asset);
    if (!region.snap || !asset || asset->metadata.rate == 0) return at;
    const TempoIndex clock(project.tempos, asset->metadata.rate);
    const auto target = clock.frame(at).value, before = played_frames(region.snap, region.stretch);
    if (before > target) throw Error(ErrorCode::invalid, "With its snap point there, the audio item would begin before the project");
    const auto frame = target - before;
    const auto tick = clock.tick({frame});
    // A tie goes to the later tick, because region_anchor gives it to the earlier one. The two then agree.
    return clock.frame({tick.value + 1}).value - frame <= frame - clock.frame(tick).value ? Tick{tick.value + 1} : tick;
}

std::uint32_t tape_stretch(int cents) {
    return static_cast<std::uint32_t>(std::lround(unit_stretch * std::pow(2.0, -cents / 1200.0)));
}

const Pattern* find_pattern(const Project& project, PatternId id) {
    const auto found = std::ranges::lower_bound(project.patterns, id, {}, &Pattern::id);
    return found == project.patterns.end() || found->id != id ? nullptr : &*found;
}

const SavedScript& find_script(const Project& project, std::string_view name) {
    const auto found = std::ranges::find(project.scripts, name, &SavedScript::name);
    if (found == project.scripts.end()) throw Error(ErrorCode::missing, "This project has no script \"" + std::string(name) + '"');
    return *found;
}

const Relation* find_relation(const Project& project, RelationKind kind, TrackId a, TrackId b) {
    const auto found = std::ranges::find_if(project.relations, [&](const Relation& relation) {
        return relation.kind == kind && ((relation.from == a && relation.to == b) || (relation.from == b && relation.to == a));
    });
    return found == project.relations.end() ? nullptr : &*found;
}

std::optional<PlacedPair> placed_pair(const Project& project, TrackId from, TrackId to, const PairMeasurement* of) {
    const auto track = [&](TrackId id) {
        const auto found = std::ranges::find(project.tracks, id, &Track::id);
        if (found == project.tracks.end()) throw Error(ErrorCode::missing, "Track does not exist");
        return found;
    };
    const auto first = track(from), second = track(to);
    std::map<unsigned, TempoIndex> clocks;
    std::map<std::tuple<AudioAssetId, AudioAssetId, std::int64_t>, PlacedPair> pairs;
    const auto plain = [](const AudioRegion& region) { return !region.muted && !region.reversed && region.stretch == unit_stretch && !region.pitch; };
    for (const auto& a : first->regions) {
        const auto* source = find_asset(project, a.asset);
        if (!plain(a) || !source || (of && of->from != a.asset)) continue;
        const auto rate = source->metadata.rate;
        const auto& clock = clocks.try_emplace(rate, project.tempos, rate).first->second;
        const auto a_start = static_cast<std::int64_t>(clock.frame(a.start).value), a_file = a_start - static_cast<std::int64_t>(a.offset);
        for (const auto& b : second->regions) {
            const auto* other = find_asset(project, b.asset);
            if (!plain(b) || !other || other->metadata.rate != rate || (of && of->to != b.asset)) continue;
            const auto b_start = static_cast<std::int64_t>(clock.frame(b.start).value), b_file = b_start - static_cast<std::int64_t>(b.offset);
            const auto begin = std::max(a_start, b_start);
            const auto end = std::min(a_start + static_cast<std::int64_t>(a.frames), b_start + static_cast<std::int64_t>(b.frames));
            if (begin >= end) continue;
            const PlacedPair here{a.asset, b.asset, b_file - a_file, rate, static_cast<std::uint64_t>(begin - a_file),
                                  static_cast<std::uint64_t>(end - a_file), static_cast<std::uint64_t>(end - begin)};
            const auto [known, added] = pairs.try_emplace({here.from, here.to, here.shift}, here);
            if (added) continue;
            auto& pair = known->second;
            pair.start = std::min(pair.start, here.start);
            pair.end = std::max(pair.end, here.end);
            pair.together += here.together;
        }
    }
    const auto longest = std::ranges::max_element(pairs, {}, [](const auto& entry) { return entry.second.together; });
    return longest == pairs.end() ? std::nullopt : std::optional(longest->second);
}

bool track_inverted_as_heard(const Project& project, TrackId id) {
    for (bool inverted = false;;) {
        const auto track = std::ranges::find(project.tracks, id, &Track::id);
        if (track == project.tracks.end()) throw Error(ErrorCode::missing, "Track does not exist");
        inverted ^= track->mix.inverted;
        if (!plays_into_parent(*track)) return inverted;
        id = track->parent;
    }
}

std::optional<HeardPair> heard_pair(const Project& project, const Relation& relation) {
    if (!relation.measured) return std::nullopt;
    const auto placed = placed_pair(project, relation.from, relation.to, &*relation.measured);
    if (!placed) return std::nullopt;
    return HeardPair{relation.measured->delay_us + placed->shift * 1'000'000 / static_cast<std::int64_t>(placed->rate),
                     (relation.measured->inverted != track_inverted_as_heard(project, relation.from)) !=
                         track_inverted_as_heard(project, relation.to)};
}

const Marker& find_section(const Project& project, std::string_view name) {
    const auto quoted = '"' + std::string(name) + '"';
    const auto found = std::ranges::find(project.markers, name, &Marker::name);
    if (found == project.markers.end()) throw Error(ErrorCode::missing, "No section is named " + quoted);
    if (std::ranges::find(std::next(found), project.markers.end(), name, &Marker::name) != project.markers.end())
        throw Error(ErrorCode::invalid, "Several markers are named " + quoted + ". Rename them or use ticks");
    if (found->length.value == 0)
        throw Error(ErrorCode::invalid, "The marker " + quoted + " is a point. Give it a length to use it as a range");
    return *found;
}

namespace {
// Tracks and then groups, and who hears whom through outputs, sends and keys. The master hears everything last.
struct ChannelGraph {
    explicit ChannelGraph(const Project& project) {
        for (const auto& track : project.tracks) channels.push_back(track.id.value);
        for (const auto& group : project.groups) channels.push_back(group.id.value);
        for (std::size_t i = 0; i < channels.size(); ++i) position.emplace(channels[i], i);
        listeners.resize(channels.size());
        for (const auto& track : project.tracks) {
            connect(track.id.value, track.output.value);
            for (const auto& send : track.sends) connect(track.id.value, send.destination.value);
            keys(track.id.value, track.inserts);
        }
        for (const auto& group : project.groups) keys(group.id.value, group.inserts);
        keys(0, project.master_inserts);
    }
    void connect(std::uint64_t from, std::uint64_t to) {
        const auto source = position.find(from);
        if (source == position.end()) throw Error(ErrorCode::invalid, "The key channel does not exist");
        if (to) listeners[source->second].push_back(position.at(to));
    }
    void keys(std::uint64_t owner, const std::vector<Insert>& inserts) {
        for (const auto& insert : inserts) if (insert.key.channel) connect(insert.key.channel, owner);
    }
    std::vector<std::uint64_t> channels;
    std::unordered_map<std::uint64_t, std::size_t> position;
    std::vector<std::vector<std::size_t>> listeners;
};
}

std::vector<TrackAudibility> track_audibility(const Project& project) {
    const auto& tracks = project.tracks;
    const bool solo = any_solo(project);
    std::vector<TrackAudibility> result(tracks.size());
    std::unordered_map<std::uint64_t, std::size_t> position;
    std::vector<std::size_t> into(tracks.size(), tracks.size());
    std::vector<bool> heard(tracks.size()), reached(tracks.size());
    for (std::size_t i = 0; i < tracks.size(); ++i) { // Parents come first.
        position.emplace(tracks[i].id.value, i);
        if (const auto parent = position.find(tracks[i].parent.value); plays_into_parent(tracks[i]) && parent != position.end())
            into[i] = parent->second;
        const bool inside = into[i] < tracks.size();
        if (inside) result[into[i]].carries = true;
        result[i].muted = tracks[i].mix.mute || (inside && result[into[i]].muted);
        heard[i] = tracks[i].mix.solo || (inside && heard[into[i]]);
    }
    for (std::size_t i = tracks.size(); i-- > 0;) {
        reached[i] = reached[i] || heard[i];
        if (into[i] < tracks.size() && reached[i]) reached[into[i]] = true;
        result[i].soloed_out = solo && !reached[i];
        result[i].passes = solo && reached[i] && !heard[i];
    }
    return result;
}

std::vector<std::uint64_t> keyed_channel_order(const Project& project) {
    const auto keyed = [](const std::vector<Insert>& inserts) {
        return std::ranges::any_of(inserts, [](const Insert& insert) { return insert.key.channel != 0; });
    };
    if (!keyed(project.master_inserts) &&
        std::ranges::none_of(project.tracks, [&](const Track& track) { return keyed(track.inserts); }) &&
        std::ranges::none_of(project.groups, [&](const Group& group) { return keyed(group.inserts); }) &&
        std::ranges::none_of(project.tracks, plays_into_parent)) return {};
    const ChannelGraph graph(project);
    std::vector<std::size_t> waiting(graph.channels.size());
    for (const auto& targets : graph.listeners) for (const auto target : targets) ++waiting[target];
    std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<>> ready;
    for (std::size_t i = 0; i < waiting.size(); ++i) if (!waiting[i]) ready.push(i);
    std::vector<std::uint64_t> order;
    while (!ready.empty()) {
        const auto next = ready.top();
        ready.pop();
        order.push_back(graph.channels[next]);
        for (const auto listener : graph.listeners[next]) if (!--waiting[listener]) ready.push(listener);
    }
    if (order.size() != graph.channels.size())
        throw Error(ErrorCode::invalid, "The key channel already hears this effect's channel, which would close a loop");
    return order;
}

std::vector<std::uint64_t> key_sources(const Project& project, std::uint64_t channel) {
    const ChannelGraph graph(project);
    std::vector<bool> hears(graph.channels.size());
    std::vector<std::size_t> pending;
    if (const auto own = graph.position.find(channel); own != graph.position.end()) pending.push_back(own->second);
    while (!pending.empty()) {
        const auto next = pending.back();
        pending.pop_back();
        if (hears[next]) continue;
        hears[next] = true;
        pending.insert(pending.end(), graph.listeners[next].begin(), graph.listeners[next].end());
    }
    std::vector<std::uint64_t> sources;
    for (std::size_t i = 0; i < hears.size(); ++i) if (!hears[i]) sources.push_back(graph.channels[i]);
    return sources;
}

namespace {

void check_tags(const DeviceTags& tags) {
    for (const auto* tag : {&tags.label, &tags.preset})
        require(tag->text.empty() ? tag->mark == SettingsMark{} : valid_name(tag->text),
                "A device label or preset name has 1 to 160 bytes and no control characters");
}

// What holds for an insert whatever project it is in.
void check_insert(const Insert& insert) {
    require(valid_device_id(insert.type), "Invalid effect ID");
    if (!insert.state.type.empty()) {
        validate_device_state(insert.state);
        require(insert.state.type == insert.type && insert.value == 0, "Invalid processor effect state");
    }
    require(insert.key == InsertKey{} || (insert.key.channel != 0 && !insert.state.type.empty()), "Invalid insert key");
    require(!insert.notes.value || !insert.state.type.empty(), "Invalid note source");
    check_tags(insert.tags);
}

void check_lane(const Automation& lane, const std::vector<Insert>& inserts, bool track) {
    const auto range = automation_range(inserts, track, lane);
    require(range.has_value(), "Automation targets a missing parameter");
    require(!lane.points.empty(), "An automation lane needs at least one point");
    Tick previous{-1};
    for (const auto& point : lane.points) {
        require(point.at.value > previous.value && point.at.value < max_tick, "Automation points must be ordered ticks");
        require(point.value >= range->first && point.value <= range->second, "Automation value out of range");
        require(std::abs(point.curve) <= automation_curve_limit, "Automation curve out of range");
        previous = point.at;
    }
}

void check_mixer(int gain, int pan) {
    require(gain >= silent_gain && gain <= max_gain && pan >= -pan_limit && pan <= pan_limit, "Invalid track gain or pan");
}

std::size_t device_bytes_of(const DeviceState& state) {
    auto bytes = state.type.size() + state.opaque.size() + state.parameters.size() * device_parameter_weight;
    for (const auto& entry : state.parameters) bytes += entry.id.size();
    for (const auto& entry : state.audio_bindings) bytes += entry.id.size() + device_parameter_weight;
    return bytes;
}

} // namespace

SoundContent sound_of(const Project& project, std::uint64_t channel) {
    if (!channel) return {{}, {}, project.master_gain, 0, false, {}, {}, project.master_inserts, project.master_effects_bypass, project.master_automation};
    if (const auto group = std::ranges::find(project.groups, GroupId{channel}, &Group::id); group != project.groups.end())
        return {{}, {}, group->gain, 0, false, {}, {}, group->inserts, group->effects_bypass, group->automation};
    const auto track = std::ranges::find(project.tracks, TrackId{channel}, &Track::id);
    if (track == project.tracks.end()) throw Error(ErrorCode::missing, "This track or group does not exist");
    SoundContent sound{track->instrument, track->instrument_tags, track->mix.gain, track->mix.pan, track->mix.inverted, track->output,
                       track->sends, track->inserts, track->effects_bypass, {}};
    for (const auto& lane : track->automation)
        if (instrument_parameter(lane).empty()) sound.automation.push_back(lane);
    return sound;
}

StoredSound::StoredSound(SoundContent content) {
    Facts facts;
    std::unordered_set<std::uint64_t> ids;
    const auto claim = [&](std::uint64_t id) {
        require(id > 0 && ids.insert(id).second, "Duplicate entity ID in a sound");
        facts.last_id = std::max(facts.last_id, id);
    };
    const auto device = [&](const DeviceState& state) {
        facts.records += state.parameters.size();
        for (const auto& entry : state.audio_bindings) facts.assets.push_back(entry.asset.value);
    };
    check_mixer(content.gain, content.pan);
    validate_device_state(content.instrument);
    check_tags(content.instrument_tags);
    require(content.instrument_tags.empty() || !audio_only(content.instrument), "A track without an instrument has no instrument label");
    device(content.instrument);
    if (content.output.value) facts.groups.push_back(content.output.value);
    if (content.sends.size() > max_sends) throw Error(ErrorCode::limit, "A track has at most 8 sends");
    std::set<GroupId> destinations;
    SendId prior{};
    for (const auto& send : content.sends) {
        claim(send.id.value);
        require(send.id > prior, "Sends must be ordered by ID");
        prior = send.id;
        require(send.destination.value && destinations.insert(send.destination).second, "The track already has a send to this group");
        require(send.gain >= silent_gain && send.gain <= max_gain, "Invalid send gain");
        facts.groups.push_back(send.destination.value);
    }
    if (content.inserts.size() > max_chain) throw Error(ErrorCode::limit, "Insert limit exceeded");
    for (const auto& insert : content.inserts) {
        claim(insert.id.value);
        check_insert(insert);
        device(insert.state);
        if (insert.key.channel) facts.channels.push_back(insert.key.channel);
        if (insert.notes.value) facts.tracks.push_back(insert.notes.value);
    }
    std::set<std::pair<std::uint64_t, std::string_view>> targets;
    for (const auto& lane : content.automation) {
        require(instrument_parameter(lane).empty() && lane.instrument.empty(), "A sound does not hold instrument automation");
        require(targets.emplace(lane.slot.value, lane.parameter).second, "Duplicate automation lane");
        check_lane(lane, content.inserts, true);
        facts.records += lane.points.size() + 1;
    }
    facts.records += content.inserts.size() + content.sends.size() + 1;
    for (auto* list : {&facts.assets, &facts.groups, &facts.channels, &facts.tracks}) {
        std::ranges::sort(*list);
        list->erase(std::ranges::unique(*list).begin(), list->end());
    }
    facts.mark = sound_mark(content);
    held_ = std::make_shared<const Held>(std::move(content), std::move(facts));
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
    require(project.next_asset_id > 0 && project.next_asset_id <= max_entity_id + 1,
            "Invalid next audio asset ID");
    if (project.assets.size() > max_audio_assets) throw Error(ErrorCode::limit, "Too many audio assets");
    AudioAssetId prior_asset{};
    std::map<std::string_view, const AudioAssetMetadata*> contents;
    for (const auto& asset : project.assets) {
        require(asset.id > prior_asset && asset.id.value < project.next_asset_id,
                "Asset IDs must be unique, ordered and below the asset allocator");
        prior_asset = asset.id;
        require(valid_name(asset.name), "Invalid audio asset name");
        validate_audio_asset_metadata(asset.metadata);
        if (asset.tempo)
            require(asset.tempo->milli_bpm >= min_tempo && asset.tempo->milli_bpm <= max_tempo &&
                        asset.tempo->first_beat < asset.metadata.frames && asset.tempo->beats_per_bar >= 1 &&
                        asset.tempo->beats_per_bar <= max_beats_per_bar,
                    "Asset tempo needs a valid BPM, a first beat inside the audio and 1 to 32 beats per bar");
        const auto [entry, added] = contents.emplace(asset.metadata.digest, &asset.metadata);
        require(added || *entry->second == asset.metadata, "Conflicting metadata for the same asset content");
        require(!asset.content || asset.content->metadata() == asset.metadata,
                "Verified audio content does not match the manifest");
    }
    if (project.sources.size() > max_entities) throw Error(ErrorCode::limit, "Project entity limit exceeded");
    std::unordered_set<std::uint64_t> ids;
    const auto check_id = [&](auto id) {
        if (ids.size() == max_entities) throw Error(ErrorCode::limit, "Project entity limit exceeded");
        require(id.value > 0 && id.value < project.next_id, "Entity ID outside allocator range");
        require(ids.insert(id.value).second, "Duplicate entity ID");
    };
    std::size_t control_points{};
    const auto check_source = [&](const MidiSource& source, SourceId& prior, const auto& claim) {
        require(source.id > prior && source.id.value < project.next_source_id,
                "Source IDs must be unique, ordered and below the source allocator");
        prior = source.id;
        require(valid_name(source.name), "Invalid MIDI source name");
        require(valid_range({}, source.length, max_tick), "Invalid MIDI source length");
        for (const auto& note : source.notes) {
            claim(note.id);
            require(valid_range(note.data.start, note.data.duration, source.length.value),
                    "Note must fit in its MIDI source");
            require(note.data.pitch <= 127 && note.data.velocity > 0 &&
                    note.data.velocity <= 127, "Invalid MIDI pitch or velocity");
        }
        const ControlLane* before{};
        for (const auto& lane : source.controls) {
            require((lane.control <= max_controller || lane.control == control_pitch_bend || lane.control == control_pressure) &&
                    (!before || before->control < lane.control) && !lane.points.empty(), "Invalid MIDI control lane");
            before = &lane;
            control_points += lane.points.size();
            if (control_points > max_control_points) throw Error(ErrorCode::limit, "Too many MIDI control points");
            const auto range = control_range(lane.control);
            Tick last{-1};
            for (const auto& point : lane.points) {
                require(point.at > last && point.at < source.length, "MIDI control points must be ordered and fit in their source");
                require(point.value >= range.first && point.value <= range.second, "MIDI control value out of range");
                require(std::abs(point.curve) <= automation_curve_limit, "Automation curve out of range");
                last = point.at;
            }
        }
    };
    SourceId prior{};
    for (const auto& source : project.sources) check_source(source, prior, check_id);
    if (project.groups.size() > max_groups) throw Error(ErrorCode::limit, "Group limit exceeded");
    std::size_t slots{}, device_bytes{};
    // The reader stops at the same limit, for instruments and effects together.
    const auto check_device = [&](const DeviceState& state) {
        device_bytes += device_bytes_of(state);
        if (device_bytes > max_project_device_bytes) throw Error(ErrorCode::limit, "Project device state exceeds its limit");
        for (const auto& entry : state.audio_bindings)
            require(find_asset(project, entry.asset) != nullptr, "Device references an absent audio asset");
    };
    const auto chain = [&](const std::vector<Insert>& inserts) {
        slots += inserts.size();
        if (inserts.size() > max_chain || slots > max_inserts) throw Error(ErrorCode::limit, "Insert limit exceeded");
        for (const auto& insert : inserts) {
            check_id(insert.id);
            check_insert(insert);
            check_device(insert.state);
        }
    };
    GroupId previous{};
    for (const auto& group : project.groups) {
        check_id(group.id);
        require(group.id > previous && valid_name(group.name), "Invalid group order or name");
        require(group.gain >= silent_gain && group.gain <= max_gain, "Invalid group gain");
        previous = group.id;
        chain(group.inserts);
    }
    chain(project.master_inserts);
    const auto destination = [&](GroupId id) {
        return !id.value || std::ranges::binary_search(project.groups, id, {}, &Group::id);
    };
    std::unordered_set<std::uint64_t> track_ids;
    std::vector<TrackId> ancestry;
    std::size_t audio_regions{};
    const auto check_clip = [&](const MidiClip& clip, const MidiSource* source, const auto& claim) {
        claim(clip.id);
        require(valid_name(clip.name), "Invalid clip name");
        require(valid_range(clip.start, clip.length, max_tick), "Invalid clip range");
        require(source != nullptr, "MIDI placement references a missing source");
        require(clip.length == source->length, "MIDI placement must cover its complete source");
    };
    const auto check_region = [&](const AudioRegion& region, const auto& claim) {
        claim(region.id);
        const auto* asset = find_asset(project, region.asset);
        require(asset != nullptr, "Track audio is absent from the manifest");
        require(region.start.value >= 0 && region.start.value < max_tick, "Invalid audio start");
        require(region.frames > 0 && region.offset < asset->metadata.frames &&
                region.frames <= asset->metadata.frames - region.offset, "Audio region exceeds its asset");
        require(region.stretch >= min_stretch && region.stretch <= max_stretch && region.pitch >= -max_region_pitch &&
                region.pitch <= max_region_pitch, "Invalid audio region stretch or pitch");
        require(region.snap < region.frames, "The snap point is outside the audio region");
        const auto played = played_frames(region);
        if (played > max_audio_asset_samples / asset->metadata.channels)
            throw Error(ErrorCode::limit, "Stretched audio exceeds the asset size limit");
        require(region.fade_in <= played && region.fade_out <= played - region.fade_in,
                "Audio region fades exceed the region");
        require(region.gain >= silent_gain && region.gain <= max_gain && region.colour <= 0xffffff,
                "Invalid audio region gain or colour");
        require(region.take_gain >= silent_gain && region.take_gain <= max_take_gain, "Invalid audio take gain");
        require(region.takes.size() < max_audio_takes && region.take <= region.takes.size(), "Too many audio takes");
        for (const auto& take : region.takes) {
            const auto* media = find_asset(project, take.asset);
            require(media != nullptr, "Take audio is absent from the manifest");
            require(media->metadata.rate == asset->metadata.rate, "Takes of one item must share a sample rate");
            require(take.offset < media->metadata.frames && region.frames <= media->metadata.frames - take.offset,
                    "Audio take exceeds its asset");
            require(take.gain >= silent_gain && take.gain <= max_take_gain, "Invalid audio take gain");
        }
    };
    for (const auto& track : project.tracks) {
        check_id(track.id);
        track_ids.insert(track.id.value);
        while (!ancestry.empty() && ancestry.back() != track.parent) ancestry.pop_back();
        require(!track.parent.value || !ancestry.empty(), "A subtrack must follow its parent inside the same folder");
        require(ancestry.size() < 8, "Track nesting exceeds eight levels");
        ancestry.push_back(track.id);
        audio_regions += track.regions.size();
        if (audio_regions > max_audio_regions) throw Error(ErrorCode::limit, "Too many audio regions");
        for (const auto& region : track.regions) check_region(region, check_id);
        const auto& external = track.midi_output;
        require(external == MidiOutputRoute{} ||
                (valid_name(external.device) && valid_name(external.name) && external.channel >= 1 &&
                 external.channel <= 16 && external.msb <= 128 && external.lsb <= 128 && external.program <= 128),
                "Invalid MIDI output, channel or patch");
        const auto& route = track.midi;
        require(route.channel <= 16 && ((route.input.empty() && route.name.empty()) ||
                (valid_name(route.input) && valid_name(route.name))), "Invalid MIDI input or channel (0 to 16)");
        require(valid_name(track.name), "Invalid track name");
        require((track.input.channels == 1 || track.input.channels == 2) &&
                track.input.first <= max_recording_input + 1 - track.input.channels, "Invalid recording input");
        require(track.input.first || track.input == TrackInput{}, "A track without an input cannot be armed or monitored");
        check_mixer(track.mix.gain, track.mix.pan);
        require(plays_into_parent(track) || destination(track.output), "A track plays into a group, the master or its parent");
        if (track.sends.size() > max_sends) throw Error(ErrorCode::limit, "A track has at most 8 sends");
        SendId prior_send{};
        for (const auto& send : track.sends) {
            check_id(send.id);
            require(send.id > prior_send, "Sends must be ordered by ID");
            prior_send = send.id;
            require(send.destination.value && destination(send.destination), "Missing stereo group");
            require(find_send(track, send.destination) == &send, "The track already has a send to this group");
            require(send.gain >= silent_gain && send.gain <= max_gain, "Invalid send gain");
        }
        chain(track.inserts);
        check_tags(track.instrument_tags);
        require(track.instrument_tags.empty() || !audio_only(track.instrument), "A track without an instrument has no instrument label");
        validate_device_state(track.instrument);
        check_device(track.instrument);
        for (const auto& clip : track.clips) check_clip(clip, find_source(project, clip.source), check_id);
    }
    PatternId prior_pattern{};
    for (const auto& pattern : project.patterns) {
        check_id(pattern.id);
        require(pattern.id > prior_pattern, "Pattern IDs must be ordered");
        prior_pattern = pattern.id;
        require(valid_name(pattern.name), "Invalid pattern name");
        require(valid_range({}, pattern.length, max_tick), "Invalid pattern length");
        for (const auto& lane : pattern.lanes) {
            check_id(lane.id);
            require(valid_name(lane.name), "Invalid pattern lane name");
            require(track_ids.contains(lane.track.value), "Pattern lane references a missing track");
            const auto* source = find_source(project, lane.source);
            require(source && source->length == pattern.length, "Pattern lane requires a source of the pattern length");
        }
    }
    (void)keyed_channel_order(project);
    std::size_t lanes{}, points{};
    const auto automated = [&](const std::vector<Automation>& automation, const std::vector<Insert>& inserts, bool track) {
        std::set<std::tuple<std::string_view, std::uint64_t, std::string_view>> targets;
        for (const auto& lane : automation) {
            require(targets.emplace(lane.instrument, lane.slot.value, lane.parameter).second, "Duplicate automation lane");
            points += lane.points.size();
            if (++lanes > max_automation_lanes || points > max_automation_points)
                throw Error(ErrorCode::limit, "Too much automation");
            check_lane(lane, inserts, track);
        }
    };
    const auto check_sleeping = [](const Automation& lane, const Track& track) {
        require(valid_device_id(lane.instrument) && lane.instrument != track.instrument.type && !instrument_parameter(lane).empty(),
                "A lane that sleeps drives another instrument than the one of its track");
    };
    const auto awake = [](const std::vector<Automation>& list) {
        require(std::ranges::all_of(list, [](const Automation& lane) { return lane.instrument.empty(); }), "This lane does not play");
    };
    const auto played = [&](const std::vector<Insert>& inserts) {
        for (const auto& insert : inserts)
            require(!insert.notes.value || track_ids.contains(insert.notes.value), "The track with the notes does not exist");
    };
    for (const auto& track : project.tracks) played(track.inserts);
    for (const auto& group : project.groups) played(group.inserts);
    played(project.master_inserts);
    for (const auto& track : project.tracks) {
        awake(track.automation);
        automated(track.automation, track.inserts, true);
        automated(track.asleep, {}, true);
        for (const auto& lane : track.asleep) check_sleeping(lane, track);
    }
    for (const auto& group : project.groups) {
        awake(group.automation);
        automated(group.automation, group.inserts, false);
    }
    awake(project.master_automation);
    automated(project.master_automation, project.master_inserts, false);
    for (const auto& placement : project.pattern_placements) {
        check_id(placement.id);
        const auto* pattern = find_pattern(project, placement.pattern);
        require(pattern != nullptr, "Pattern placement references a missing pattern");
        require(valid_range(placement.start, pattern->length, max_tick), "Invalid pattern placement range");
    }
    if (project.markers.size() > max_markers) throw Error(ErrorCode::limit, "Too many markers");
    const Marker* prior_marker{};
    for (const auto& marker : project.markers) {
        check_id(marker.id);
        require(valid_name(marker.name), "Invalid marker name");
        require(marker.start.value >= 0 && marker.start.value < max_tick && marker.length.value >= 0 &&
                marker.length.value <= max_tick - marker.start.value, "Invalid marker range");
        require(!prior_marker || std::tie(prior_marker->start, prior_marker->id) < std::tie(marker.start, marker.id),
                "Markers must be ordered by start");
        prior_marker = &marker;
    }
    if (project.relations.size() > max_relations) throw Error(ErrorCode::limit, "Too many relations");
    const Relation* prior_relation{};
    std::set<std::tuple<RelationKind, TrackId, TrackId>> related;
    for (const auto& relation : project.relations) {
        check_id(relation.id);
        require(track_ids.contains(relation.from.value) && track_ids.contains(relation.to.value), "A relation needs two tracks of the project");
        require(relation.from != relation.to, "A track cannot relate to itself");
        require(relation.note.empty() || valid_name(relation.note), "Invalid relation note");
        if (const auto& measured = relation.measured) {
            const auto *from = find_asset(project, measured->from), *to = find_asset(project, measured->to);
            require(measurable(relation.kind) && from && to, "A measurement needs two recordings of the project");
            require(measured->strength <= 1000 && measured->clarity <= 1000 && measured->version > 0 && measured->frames > 0 &&
                    measured->start < from->metadata.frames && measured->frames <= from->metadata.frames - measured->start,
                    "Invalid measurement of a relation");
        }
        require(related.emplace(relation.kind, std::min(relation.from, relation.to), std::max(relation.from, relation.to)).second,
                "Two tracks have one relation of each kind");
        require(!prior_relation || prior_relation->id < relation.id, "Relations must be ordered by ID");
        prior_relation = &relation;
    }
    if (project.scripts.size() > max_scripts) throw Error(ErrorCode::limit, "A project holds at most 64 scripts");
    std::size_t script_bytes = 0;
    std::set<std::string_view> script_names;
    const SavedScript* prior_script{};
    const auto script_text = [](std::string_view text) {
        return valid_utf8(text) && std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 && c != '\n' && c != '\r' && c != '\t'; });
    };
    for (const auto& script : project.scripts) {
        check_id(script.id);
        require(valid_name(script.name), "Invalid script name");
        require(script_names.insert(script.name).second, "Two scripts have the same name");
        if (script.source.size() > max_script_bytes) throw Error(ErrorCode::limit, "A script is limited to 64 KiB");
        if (script.arguments.size() > max_script_argument_bytes) throw Error(ErrorCode::limit, "The saved arguments of a script are limited to 4 KiB");
        script_bytes += script.source.size() + script.arguments.size();
        require(script_text(script.source) && script_text(script.arguments), "A script must be UTF-8 text without control characters");
        require(script.arguments.empty() || (script.arguments.front() == '{' && script.arguments.back() == '}'), "Script arguments are a JSON object");
        require(script.seed <= max_entity_id, "Invalid script seed");
        require(valid_name(script.runtime), "Invalid script runtime");
        const auto& made = script.results;
        require(made.first <= made.end && made.end <= project.next_id && made.first_source <= made.end_source && made.end_source <= project.next_source_id,
                "Invalid results of a script");
        require(!prior_script || prior_script->id < script.id, "Scripts must be ordered by ID");
        prior_script = &script;
    }
    if (script_bytes > max_all_script_bytes) throw Error(ErrorCode::limit, "The scripts of a project are limited to 1 MiB");
    if (project.part_variants.size() > max_part_variants) throw Error(ErrorCode::limit, "Too many variants (1,024)");
    std::map<VariantId, bool> variants; // Whether a part has it.
    VariantId prior_variant{};
    for (const auto& variant : project.part_variants) {
        check_id(variant.id);
        require(variant.id > prior_variant, "Variants must be ordered by ID");
        prior_variant = variant.id;
        require(valid_name(variant.name) && variant.colour <= 0xffffff, "Invalid variant name or colour");
        variants.emplace(variant.id, false);
    }
    const KeptAudio* prior_kept{};
    for (const auto& kept : project.kept_audio) {
        require(!prior_kept || prior_kept->variant < kept.variant, "A variant keeps one audio, in the order of the variants");
        require(!kept.variant.value || variants.contains(kept.variant), "Audio is kept for a variant that does not exist");
        require(find_asset(project, kept.asset) != nullptr, "The kept audio of a variant is an asset of the project. variants.forget-audio lets it go");
        require(kept.time <= max_entity_id, "Invalid time of kept audio");
        prior_kept = &kept;
    }
    const auto known = [&](VariantId id) {
        if (!id.value) return true;
        const auto found = variants.find(id);
        if (found == variants.end()) return false;
        return found->second = true;
    };
    // The versions that wait are ordered and differ from the one that sounds, and Original is always there.
    const auto check_versions = [&](VariantId active, const auto& versions) {
        if (versions.size() >= max_part_versions) throw Error(ErrorCode::limit, "A part has at most 32 versions");
        require(known(active) && !versions.empty() && (!active.value || !versions.front().variant.value),
                "A part has Original and at least one variant");
        VariantId last{};
        for (std::size_t i = 0; i < versions.size(); ++i) {
            require(known(versions[i].variant) && versions[i].variant != active && (!i || last < versions[i].variant),
                    "The versions of a part must be ordered and different");
            last = versions[i].variant;
        }
    };
    const Part* prior_part{};
    std::size_t waiting{};
    for (const auto& part : project.parts) {
        check_id(part.id);
        const bool row = part.track == pattern_row;
        require(row || track_ids.contains(part.track.value), "A part needs a track of the project");
        require(valid_range(part.start, part.length, max_tick), "Invalid part range");
        require(!prior_part || prior_part->track < part.track || (prior_part->track == part.track && prior_part->end() <= part.start),
                "Parts must be ordered and must not overlap");
        prior_part = &part;
        check_versions(part.active, part.versions);
        for (const auto& version : part.versions) {
            ++waiting;
            std::unordered_set<std::uint64_t> own;
            const auto check_own = [&](auto id) {
                if (++waiting > max_waiting_entities)
                    throw Error(ErrorCode::limit, "The versions that are not playing hold more than 100,000 notes and items");
                require(id.value > 0 && id.value < project.next_id, "Entity ID outside allocator range");
                require(own.insert(id.value).second, "Duplicate entity ID in a version");
            };
            const auto inside = [&](Tick start) { return start >= part.start && start < part.end(); };
            for (const auto& placement : version.content.placements) {
                check_own(placement.id);
                const auto* pattern = find_pattern(project, placement.pattern);
                require(row && pattern && valid_range(placement.start, pattern->length, max_tick) && inside(placement.start),
                        "A version of the pattern row places patterns of the project inside its part");
            }
            if (row) {
                require(version.content == PartContent{{}, {}, {}, {}, version.content.placements}, "The pattern row holds only patterns");
                continue;
            }
            const auto& owner = *std::ranges::find(project.tracks, part.track, &Track::id);
            SourceId prior_source{};
            for (const auto& source : version.content.sources) check_source(source, prior_source, check_own);
            for (const auto& clip : version.content.clips) {
                const auto found = std::ranges::lower_bound(version.content.sources, clip.source, {}, &MidiSource::id);
                const bool stored = found != version.content.sources.end() && found->id == clip.source;
                check_clip(clip, stored ? &*found : find_source(project, clip.source), check_own);
                require(inside(clip.start), "A clip of a version starts outside its part");
            }
            audio_regions += version.content.regions.size();
            if (audio_regions > max_audio_regions) throw Error(ErrorCode::limit, "Too many audio regions");
            for (const auto& region : version.content.regions) {
                check_region(region, check_own);
                require(inside(region.start), "An audio item of a version starts outside its part");
            }
            automated(version.content.automation, {}, true);
            for (const auto& lane : version.content.automation) {
                if (!lane.instrument.empty()) check_sleeping(lane, owner);
                require(!instrument_parameter(lane).empty() && inside(lane.points.front().at) && inside(lane.points.back().at),
                        "A version holds instrument automation inside its part");
            }
        }
    }
    std::size_t sound_records{}, sound_bytes{};
    std::unordered_set<const std::uint8_t*> states;
    const SoundPart* prior_sound{};
    for (const auto& sound : project.sounds) {
        check_id(sound.id);
        const auto track = std::ranges::find(project.tracks, TrackId{sound.channel}, &Track::id);
        const bool plays = track != project.tracks.end();
        require(!sound.channel || plays || destination({sound.channel}), "A sound needs a track or group of the project");
        require(!prior_sound || prior_sound->channel < sound.channel, "Sounds must be ordered by channel");
        prior_sound = &sound;
        check_versions(sound.active, sound.versions);
        for (const auto& version : sound.versions) {
            const auto& facts = version.content.facts();
            const auto& content = *version.content;
            require(facts.last_id < project.next_id, "Entity ID outside allocator range");
            for (const auto id : facts.assets) require(find_asset(project, {id}) != nullptr, "Device references an absent audio asset");
            for (const auto id : facts.tracks) require(track_ids.contains(id), "The track with the notes does not exist");
            for (const auto id : facts.channels)
                require(track_ids.contains(id) || destination({id}), "The key channel of a waiting sound does not exist");
            for (const auto id : facts.groups)
                require(plays && (destination({id}) || (id == content.output.value && id == track->parent.value)),
                        "A waiting sound plays into a group, the master or its parent");
            if (!plays) {
                require(content.instrument == DeviceState{} && !content.pan && !content.inverted, "Only a track has an instrument, pan and polarity");
                require(std::ranges::none_of(content.automation, [](const Automation& lane) { return !lane.slot.value && lane.parameter != "gain"; }),
                        "Automation targets a missing parameter");
            }
            const auto count = [&](const DeviceState& state) {
                if (!state.opaque.empty() && states.insert(state.opaque.view().data()).second) sound_bytes += state.opaque.size();
            };
            count(content.instrument);
            for (const auto& insert : content.inserts) count(insert.state);
            sound_records += facts.records;
        }
    }
    if (sound_records > max_waiting_sound_records)
        throw Error(ErrorCode::limit, "The sounds that are not playing hold more than 1,000,000 settings and automation points");
    if (sound_bytes > max_waiting_sound_bytes)
        throw Error(ErrorCode::limit, "The sounds that are not playing hold more than 64 MB of plug-in settings");
    require(std::ranges::all_of(variants, [](const auto& entry) { return entry.second; }), "A variant belongs to at least one part or sound");
}

std::optional<std::pair<int, int>> automation_range(const std::vector<Insert>& chain, bool track, const Automation& lane) {
    if (lane.slot.value == 0) {
        if (lane.parameter == "gain") return std::pair{silent_gain, max_gain};
        if (track && lane.parameter == "pan") return std::pair{-pan_limit, pan_limit};
        const auto parameter = instrument_parameter(lane);
        if (track && valid_device_id(parameter)) return std::pair{-max_automation_value, max_automation_value};
        return {};
    }
    const auto insert = std::ranges::find(chain, lane.slot, &Insert::id);
    if (insert == chain.end() || insert->state.type.empty() || lane.parameter.empty() || lane.parameter.size() > 96 ||
        std::ranges::any_of(lane.parameter, [](unsigned char c) { return c <= ' ' || c == '"'; }))
        return {};
    return std::pair{-max_automation_value, max_automation_value};
}

double automation_value(const Automation& lane, Tick at, ParameterScale scale, double low, double high) noexcept {
    const auto& points = lane.points;
    if (points.empty()) return 0;
    const auto next = std::ranges::upper_bound(points, at.value, {}, [](const AutomationPoint& p) { return p.at.value; });
    if (next == points.begin()) return points.front().value;
    if (next == points.end()) return points.back().value;
    const auto& before = *std::prev(next);
    const auto t = static_cast<double>(at.value - before.at.value) / static_cast<double>(next->at.value - before.at.value);
    const auto a = scale_position(scale, low, high, before.value), b = scale_position(scale, low, high, next->value);
    return scale_value(scale, low, high, a + automation_progress(before.curve, t) * (b - a));
}

} // namespace kj
