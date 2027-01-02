#pragma once

#include <algorithm>
#include <string_view>
#include <array>
#include <kj/timing.hpp>
#include <kj/devices.hpp>
#include <kj/assets.hpp>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

namespace kj {

struct NoteData {
    Tick start;
    Tick duration;
    unsigned pitch{};
    unsigned velocity{};
    bool operator==(const NoteData&) const = default;
};

struct Note {
    NoteId id;
    NoteData data;
    bool operator==(const Note&) const = default;
};

struct MidiClip {
    ClipId id;
    std::string name;
    Tick start;
    Tick length;
    SourceId source;
    bool operator==(const MidiClip&) const = default;
};

inline constexpr int max_automation_value = 1'000'000'000;
inline constexpr std::size_t max_automation_lanes = 256, max_automation_points = 65'536;
struct AutomationPoint {
    Tick at;
    int value{};
    int curve{}; // Shape of the segment that starts here, see automation_progress().
    bool operator==(const AutomationPoint&) const = default;
};

inline constexpr std::size_t max_control_points = 262'144; // In all sources of a project.
// ADR-058: MIDI controls of a source. Numbers 0 to 119 are controllers.
inline constexpr unsigned control_pitch_bend = 128, control_pressure = 129, max_controller = 119, control_sustain = 64;
inline constexpr int pitch_bend_limit = 8192;
// "pitch-bend", "pressure" or "cc0" to "cc119".
std::string control_name(unsigned control);
std::optional<unsigned> decode_control(std::string_view) noexcept;
constexpr std::pair<int, int> control_range(unsigned control) {
    return control == control_pitch_bend ? std::pair{-pitch_bend_limit, pitch_bend_limit - 1} : std::pair{0, 127};
}
// The value a control has at rest, as "reset all controllers" sets it. Volume and pan have none.
std::optional<int> control_rest(unsigned control) noexcept;
// Points in ticks from the start of the source, with the shape of automation lanes. The first and last values hold
// outside, for every note of this source and of no other. Values are those of MIDI, with a pitch bend from -8192 to 8191.
struct ControlLane {
    unsigned control{};
    std::vector<AutomationPoint> points;
    bool operator==(const ControlLane&) const = default;
};

struct MidiSource {
    SourceId id;
    std::string name;
    Tick length;
    std::vector<Note> notes;
    std::vector<ControlLane> controls{}; // Ordered by control number, one lane each, none empty.
    bool operator==(const MidiSource&) const = default;
};

struct PatternLane {
    PatternLaneId id;
    std::string name;
    TrackId track;
    SourceId source;
    bool operator==(const PatternLane&) const = default;
};

struct Pattern {
    PatternId id;
    std::string name;
    Tick length;
    std::vector<PatternLane> lanes;
    bool operator==(const Pattern&) const = default;
};

struct PatternPlacement {
    PatternPlacementId id;
    PatternId pattern;
    Tick start;
    bool operator==(const PatternPlacement&) const = default;
};

inline constexpr std::size_t max_markers = 1024;

// TIME-003 (ADR-052) named arrangement section on the project timeline. Length zero is a point marker.
struct Marker {
    MarkerId id;
    std::string name;
    Tick start;
    Tick length;
    bool operator==(const Marker&) const = default;
};

// ADR-093: what a track holds, for people and agents that open the session. It changes nothing in the sound.
enum class TrackRole : unsigned char { none, instrument, take, microphone, direct, room };
inline constexpr std::array<std::string_view, 6> track_roles{"none", "instrument", "take", "microphone", "direct", "room"};

// ADR-093: something known about two tracks that the project cannot derive by itself. Parents, sends and keys are
// read from the tracks and never repeated here.
enum class RelationKind : unsigned char { alternative, doubled, same_source, bleed };
enum class RelationState : unsigned char { proposed, confirmed, rejected }; // A rejected one stays, so that nobody proposes it again.
enum class RelationAuthor : unsigned char { musician, agent };
inline constexpr std::array<std::string_view, 4> relation_kinds{"alternative", "double", "same-source", "bleed"};
inline constexpr std::array<std::string_view, 3> relation_states{"proposed", "confirmed", "rejected"};
inline constexpr std::array<std::string_view, 2> relation_authors{"musician", "agent"};
inline constexpr std::size_t max_relations = 4096;

constexpr std::string_view name_of(TrackRole item) { return track_roles[static_cast<std::size_t>(item)]; }
constexpr std::string_view name_of(RelationKind item) { return relation_kinds[static_cast<std::size_t>(item)]; }
constexpr std::string_view name_of(RelationState item) { return relation_states[static_cast<std::size_t>(item)]; }
constexpr std::string_view name_of(RelationAuthor item) { return relation_authors[static_cast<std::size_t>(item)]; }
// Reads a name from one of the lists above. The error names the choices.
template<class Item, std::size_t Count>
Item item_named(const std::array<std::string_view, Count>& names, std::string_view text) {
    const auto found = std::ranges::find(names, text);
    if (found != names.end()) return static_cast<Item>(found - names.begin());
    std::string choices;
    for (const auto name : names) choices += (choices.empty() ? "" : ", ") + std::string(name);
    throw Error(ErrorCode::invalid, "Expected one of: " + choices);
}

// How two recordings of the same sound relate, measured by KJ. It belongs to the recordings, which never change, so it
// stays true after every edit. Delays count from the start of each file.
struct PairMeasurement {
    AudioAssetId from, to;
    std::int64_t delay_us{}; // The sound is this much later in the file `to` than in the file `from`.
    bool inverted{};
    unsigned strength{}, clarity{}; // Permille: how much agrees, and how far the other polarity falls behind.
    std::uint64_t start{}, frames{}; // The compared range of `from`.
    unsigned version{}; // Of the analysis.
    bool clear() const noexcept { return strength >= 200 && clarity >= 100; }
    bool operator==(const PairMeasurement&) const = default;
};

struct Relation {
    RelationId id;
    RelationKind kind{};
    TrackId from, to; // Bleed: the sound of `from` is heard in `to`. The other kinds read the same both ways.
    RelationState state{};
    RelationAuthor author{};
    std::string note{}; // May be empty.
    std::optional<PairMeasurement> measured{}; // Same source and bleed only.
    bool operator==(const Relation&) const = default;
};

// SCRIPT-001 S7 (ADR-132): a Lua program that travels with the project. It never runs by itself, and the music that it
// made is ordinary music that does not need it.
struct SavedScript {
    // What its last saved run made. A run takes IDs in a row and nobody uses them again, so two ranges say it all. What
    // was removed since is simply no longer found. Both ends are zero when nothing was made.
    struct Results {
        std::uint64_t first{}, end{}, first_source{}, end_source{}; // Half open.
        bool operator==(const Results&) const = default;
    };
    ScriptId id;
    std::string name;        // Unique among the scripts, because other scripts and clients call it by name.
    std::string source;      // May be empty.
    std::string arguments{}; // A JSON object, or empty.
    std::uint64_t seed{};
    std::string runtime;     // The language that it was written for.
    Results results{};
    bool operator==(const SavedScript&) const = default;
};
inline constexpr std::string_view script_runtime = "Lua 5.5";
inline constexpr std::size_t max_scripts = 64, max_script_bytes = 64 * 1024, max_script_argument_bytes = 4096, max_all_script_bytes = 1024 * 1024;

inline constexpr int silent_gain = -6001;
inline constexpr int min_gain = -6000;
inline constexpr int max_gain = 1200;
// Take gain, for example from normalization, reaches further so quiet recordings can reach full scale (ADR-034).
inline constexpr int max_take_gain = 6000;
inline constexpr int pan_limit = 1000;

struct TrackMix {
    int gain{}, pan{};
    bool mute{};
    bool solo{}; // Listening state, not music (ADR-073): no revision, no undo step, and exports ignore it by default.
    bool inverted{}; // Polarity (ADR-092): the signal is multiplied by -1 before the inserts, children included.
    bool operator==(const TrackMix&) const = default;
};

inline constexpr std::size_t max_groups = 16, max_chain = 8, max_inserts = 512;

// ROUTE-002: the signal that drives an effect's detector in place of its own input (ADR-055).
struct InsertKey {
    std::uint64_t channel{}; // Track or group ID; zero means the effect listens to itself.
    bool pre{};              // Before the channel's fader and mute instead of after them.
    bool operator==(const InsertKey&) const = default;
};

// ADR-105: which settings a device had when somebody described them. `readable` covers what every client can read: the
// value, the parameters and the bound audio. `hidden` covers the opaque state, such as a file that a plug-in loaded.
// These are change detectors, not content addresses. Zero equals no settings, so such a mark is always out of date.
struct SettingsMark {
    std::uint64_t readable{}, hidden{};
    bool operator==(const SettingsMark&) const = default;
};
SettingsMark settings_mark(const DeviceState&, int value = 0);
std::uint64_t hidden_mark(const DeviceBlob&); // FNV-1a 64, never zero.

// Words about the settings of a device, with the settings they were written for. An empty text is no tag.
struct DeviceTag {
    std::string text;
    SettingsMark mark;
    bool operator==(const DeviceTag&) const = default;
};
struct DeviceTags {
    DeviceTag label{};  // What a person or an agent wrote, such as the cabinet that a plug-in loaded.
    DeviceTag preset{}; // The name of the preset applied last. The library can rename or remove it later.
    bool empty() const noexcept { return label.text.empty() && preset.text.empty(); }
    bool operator==(const DeviceTags&) const = default;
};
// Keeps the tags that were current for `before` current for `after`, when KJ only rewrites the same settings.
void carry_tags(DeviceTags&, SettingsMark before, SettingsMark after);

// A static kernel insert uses value. A retained processor effect keeps its complete
// configuration in state, whose type equals the insert type, and ignores value.
struct Insert {
    SlotId id;
    std::string type;
    int value{};
    bool bypass{};
    DeviceState state{};
    InsertKey key{};
    TrackId notes{}; // The track whose notes play this effect (ADR-089). Zero is the insert's own track.
    DeviceTags tags{};
    bool operator==(const Insert&) const = default;
};

// The effects of a channel that sound: none while its whole chain is bypassed (ADR-104), and never one that is itself.
inline auto sounding(const std::vector<Insert>& inserts, bool chain_bypass) {
    return inserts | std::views::filter([chain_bypass](const Insert& insert) { return !chain_bypass && !insert.bypass; });
}

// AUTO-001 parameter automation. A lane holds breakpoints in project ticks with linear
// interpolation between them and the first and last values held outside. Slot zero addresses
// the channel mixer: "gain" in centi-dB and, on tracks, "pan" in permille. With the prefix
// "instrument:" it addresses a parameter of the track instrument (ADR-058). A nonzero slot is a
// processor insert of the same channel and the parameter is its stable ID. Its values follow the
// parameter's scale at the schema of the insert state: thousandths of the unit, or millionths of a
// normalized range (ADR-053).
struct Automation {
    SlotId slot{};
    std::string parameter;
    std::vector<AutomationPoint> points;
    // Only on a lane that sleeps (ADR-128): the type of the instrument that it drives, while the track has another one.
    std::string instrument{};
    bool operator==(const Automation&) const = default;
};

inline constexpr std::string_view instrument_lane_prefix = "instrument:";
// The parameter ID when the lane drives the track instrument, or an empty view.
constexpr std::string_view instrument_parameter(SlotId slot, std::string_view parameter) {
    return slot.value == 0 && parameter.starts_with(instrument_lane_prefix) ? parameter.substr(instrument_lane_prefix.size())
                                                                           : std::string_view{};
}
constexpr std::string_view instrument_parameter(const Automation& lane) { return instrument_parameter(lane.slot, lane.parameter); }

struct Group {
    GroupId id;
    std::string name;
    int gain{};
    std::vector<Insert> inserts{};
    std::vector<Automation> automation{};
    bool effects_bypass{}; // The whole chain (ADR-104). Every insert keeps its own switch.
    bool operator==(const Group&) const = default;
};

inline constexpr std::size_t max_audio_regions = 4096;

// A placement of a contiguous frame range of one audio asset. Offset and length are
// counted in the asset's own frames so splits and trims stay sample-exact. AUDIO-002 fades
// are also in asset frames from each end, use an equal-power curve and never overlap.
// Format 16 alternate take of an audio item (ADR-034 phase 2). The item's own asset, offset and take gain are
// the active take; alternates share its length and sample rate and are swapped in by SelectTake.
inline constexpr std::size_t max_audio_takes = 16;
struct AudioTake {
    AudioAssetId asset;
    std::uint64_t offset{};
    int gain{};
    bool operator==(const AudioTake&) const = default;
};

inline constexpr std::uint32_t unit_stretch = 1'000'000, min_stretch = unit_stretch / 4, max_stretch = unit_stretch * 4;
inline constexpr int max_region_pitch = 2400;

struct AudioRegion {
    AudioRegionId id;
    AudioAssetId asset;
    Tick start;
    std::uint64_t offset{};
    std::uint64_t frames{};
    std::uint64_t fade_in{}, fade_out{};
    // Format 13 item properties. Gain is centi-dB like the mixer; colour is 0xRRGGBB, 0 for the track colour.
    // A reversed region plays its source window backwards; fades stay on its timeline ends.
    int gain{};
    bool muted{}, reversed{};
    std::uint32_t colour{};
    // Format 14 item group, 0 for none. Grouped items select and move together.
    std::uint32_t group{};
    // Format 15 take gain in centi-dB, set by normalization and applied before the item gain (ADR-034).
    int take_gain{};
    // Format 16 inactive takes, in order. The active take is position `take` among all takes.
    std::vector<AudioTake> takes{};
    std::uint32_t take{};
    // Format 21 played length over source length in millionths, and pitch in cents (ADR-057). `offset` and `frames` stay
    // a source window; fades and everything on the timeline count played frames, still at the asset's rate.
    std::uint32_t stretch{unit_stretch};
    int pitch{};
    // Format 30 snap point: the source frames that play before the accent, 0 for none (ADR-097).
    std::uint64_t snap{};
    bool operator==(const AudioRegion&) const = default;
};

// Frames the timeline spends on `frames` of source, and the source frames behind `played` timeline frames.
constexpr std::uint64_t played_frames(std::uint64_t frames, std::uint32_t stretch) {
    return stretch == unit_stretch ? frames : std::max<std::uint64_t>(1, (frames * stretch + unit_stretch / 2) / unit_stretch);
}
constexpr std::uint64_t played_frames(const AudioRegion& region) { return played_frames(region.frames, region.stretch); }
constexpr std::uint64_t source_frames(std::uint64_t played, std::uint32_t stretch) {
    return stretch == unit_stretch ? played : (played * unit_stretch + stretch / 2) / stretch;
}
// The stretch at which plain resampling moves the pitch by `cents`, as on tape or in a sampler.
std::uint32_t tape_stretch(int cents);

// ADR-076: a copy of a track's signal to a group, after the track's effects. A track has at most one send to each group,
// ordered by ID.
inline constexpr std::size_t max_sends = 8;
struct Send {
    SendId id;
    GroupId destination;
    int gain{};         // Centi-dB, like the fader.
    bool pre{};         // Before the fader, pan and their automation. Mute and solo silence it either way.
    bool enabled{true}; // Off is silent and keeps the level.
    bool operator==(const Send&) const = default;
};

struct MidiOutputRoute {
    std::string device{}, name{};
    unsigned channel{1};
    unsigned msb{128}, lsb{128}, program{128}; // 0..127 on the wire, 128 means omit.
    bool operator==(const MidiOutputRoute&) const = default;
};

struct MidiRoute {
    std::string input{}, name{};
    unsigned channel{}; // Empty pair and channel zero select all.
    bool operator==(const MidiRoute&) const = default;
};

// AUDIO-005 (ADR-101): what a track records and hears live. Inputs of the audio device are numbered from one. The project
// keeps the numbers, because the names belong to one computer.
inline constexpr unsigned max_recording_input = 256;
struct TrackInput {
    unsigned first{};     // The first input; zero is none.
    unsigned channels{1}; // 1, or 2 for a stereo pair.
    bool armed{};         // The next recording writes a take on this track.
    bool monitor{};       // The musician hears the input through the effects that add no delay.
    bool operator==(const TrackInput&) const = default;
};

struct Track {
    TrackId id;
    std::string name;
    std::vector<MidiClip> clips;
    DeviceState instrument{};
    TrackMix mix{};
    GroupId output{}; // A group, zero for the master, or the ID of the parent track (ADR-091).
    std::vector<Send> sends{};
    std::vector<Insert> inserts{};
    TrackId parent{};
    std::vector<AudioRegion> regions{};
    std::vector<Automation> automation{};
    MidiRoute midi{};
    MidiOutputRoute midi_output{};
    TrackRole role{};
    TrackInput input{};
    bool effects_bypass{}; // The whole chain (ADR-104). Every insert keeps its own switch.
    DeviceTags instrument_tags{};
    // Lanes for the instrument of a sound that waits (ADR-128). They play again when that sound is chosen.
    std::vector<Automation> asleep{};
    bool operator==(const Track&) const = default;
};

// VARIANT-001 (ADR-118): versions of what a track plays. The project holds only what sounds. The other versions wait here.
inline constexpr std::size_t max_part_variants = 1024, max_part_versions = 32;
inline constexpr std::size_t max_waiting_entities = 100'000;

// A name for one alternative, on every part that it covers. ID zero is Original: what was there before the first variant.
struct PartVariant {
    VariantId id;
    std::string name;
    std::uint32_t colour{}; // 0xRRGGBB, zero for none.
    bool away{};            // Put away: kept, but not offered.
    bool operator==(const PartVariant&) const = default;
};

// What a part plays: the clips and items that start in its range, and the instrument automation inside it, also for an
// instrument of another sound. A MIDI source
// is here when only this version uses it. Otherwise the clip names a source of the project. IDs are unique inside a
// version and can equal those of other versions and of the project.
struct PartContent {
    std::vector<MidiSource> sources{}; // Ordered by ID.
    std::vector<MidiClip> clips{};
    std::vector<AudioRegion> regions{};
    std::vector<Automation> automation{};
    std::vector<PatternPlacement> placements{}; // Only in the pattern row, where nothing else is.
    bool operator==(const PartContent&) const = default;
};
struct PartVersion {
    VariantId variant;
    PartContent content{};
    bool operator==(const PartVersion&) const = default;
};
// The pattern placements of the song are a row of their own, because a pattern plays several tracks (ADR-135).
inline constexpr TrackId pattern_row{};
// One track, or the pattern row, over [start, start + length). The parts of a track never overlap.
struct Part {
    PartId id;
    TrackId track;
    Tick start, length;
    VariantId active{};                  // The version that sounds. Its content is in the track.
    std::vector<PartVersion> versions{}; // The others, ordered by variant. Original is one of them or active.
    Tick end() const noexcept { return {start.value + length.value}; }
    bool operator==(const Part&) const = default;
};

// ADR-128: the sound of a channel. Instrument automation is not here, because it belongs to what a part plays. Mute is
// not here either: it says whether the channel plays, in every sound. IDs are unique inside a sound and can equal
// those of other sounds and of the project.
struct SoundContent {
    DeviceState instrument{};     // Tracks only, like the label, pan, polarity, output and sends.
    DeviceTags instrument_tags{};
    int gain{}, pan{};
    bool inverted{};
    GroupId output{};
    std::vector<Send> sends{};
    std::vector<Insert> inserts{};
    bool effects_bypass{};
    std::vector<Automation> automation{}; // Fader, pan and effects, over the whole song.
    bool operator==(const SoundContent&) const = default;
};

// A sound that waits. Copies of a project share it, so that an edit or an undo step costs nothing for it. It is checked
// once, when it is made. Its references to other objects are listed, for the checks that depend on the project.
class StoredSound {
public:
    struct Facts {
        std::vector<std::uint64_t> assets{}, groups{}, channels{}, tracks{}; // Bound audio, output and sends, keys, note sources.
        std::uint64_t last_id{};
        std::size_t records{}; // Inserts, sends, lanes, points and parameters.
        std::uint64_t mark{};  // Changes with the content.
    };
    explicit StoredSound(SoundContent content);
    const SoundContent& operator*() const noexcept { return held_->content; }
    const SoundContent* operator->() const noexcept { return &held_->content; }
    const Facts& facts() const noexcept { return held_->facts; }
    bool operator==(const StoredSound& other) const {
        return held_ == other.held_ || (held_->facts.mark == other.held_->facts.mark && held_->content == other.held_->content);
    }
private:
    struct Held { SoundContent content; Facts facts; };
    std::shared_ptr<const Held> held_;
};

struct SoundVersion {
    VariantId variant;
    StoredSound content;
    bool operator==(const SoundVersion&) const = default;
};
// The versions of the sound of one channel, over the whole song.
struct SoundPart {
    PartId id;
    std::uint64_t channel{};              // A track or group ID, or zero for the master.
    VariantId active{};                   // The version that sounds. Its content is in the channel.
    std::vector<SoundVersion> versions{}; // The others, ordered by variant. Original is one of them or active.
    bool operator==(const SoundPart&) const = default;
};
// ADR-134: a render of the whole song in one version, kept to hear it when its plug-ins are gone.
struct KeptAudio {
    VariantId variant; // Zero is Original.
    AudioAssetId asset;
    std::uint64_t time{}; // When it was rendered, in seconds since 1970. Zero when unknown.
    bool operator==(const KeptAudio&) const = default;
};
inline constexpr std::size_t max_waiting_sound_records = 1'000'000;
inline constexpr std::size_t max_waiting_sound_bytes = 64 * 1024 * 1024; // Opaque plug-in state, equal states once.

struct Project {
    std::string name;
    std::uint64_t next_id{1};
    std::vector<Track> tracks;
    std::vector<MidiSource> sources{};
    std::uint64_t next_source_id{1};
    std::vector<TempoPoint> tempos{{{1}, {}, 120'000}};
    std::vector<MeterPoint> meters{{{2}, {}, {}}};
    std::uint64_t next_timing_id{3};
    int master_gain{};
    std::vector<AudioAsset> assets{};
    std::uint64_t next_asset_id{1};
    std::vector<Pattern> patterns{};
    std::vector<PatternPlacement> pattern_placements{};

    std::vector<Group> groups{};
    // Inserts on the master bus, applied after group summing and before the master gain. Channel ID 0.
    std::vector<Insert> master_inserts{};
    std::vector<Automation> master_automation{};
    bool master_effects_bypass{};
    // Ordered by start, then ID.
    std::vector<Marker> markers{};
    std::vector<Relation> relations{}; // Ordered by ID.
    std::vector<PartVariant> part_variants{}; // Ordered by ID. Each one is a version of at least one part or sound.
    std::vector<Part> parts{};                // Ordered by track, then start.
    std::vector<SoundPart> sounds{};          // Ordered by channel, the master first.
    std::vector<SavedScript> scripts{};       // Ordered by ID.
    std::vector<KeptAudio> kept_audio{};      // Ordered by variant, one for each.

    Project() = default;
    Project(std::string name, unsigned initial_tempo, std::uint64_t next_id,
            std::vector<Track> tracks, std::vector<MidiSource> sources = {},
            std::uint64_t next_source_id = 1);
    unsigned initial_tempo() const noexcept { return tempos.front().milli_bpm; }
    bool operator==(const Project&) const = default;
};

inline constexpr std::size_t max_entities = 100'000;
inline constexpr std::size_t max_project_device_bytes = 16 * 1024 * 1024;
void validate(const Project& project);
// Solo is stored with the track but is not part of the music (ADR-073).
inline bool measurable(RelationKind kind) noexcept { return kind == RelationKind::same_source || kind == RelationKind::bleed; }
// The recordings that two tracks play together, untouched by stretch, pitch or reverse. Cuts of one pair of files that
// keep their distance count as one. Of several pairs it is the one that sounds together the longest.
struct PlacedPair {
    AudioAssetId from, to;
    std::int64_t shift{};  // Frames that `to` is placed later than `from`, from file start to file start.
    unsigned rate{};
    std::uint64_t start{}, end{}, together{}; // The span in `from`, and how much of it sounds.
};
std::optional<PlacedPair> placed_pair(const Project&, TrackId from, TrackId to, const PairMeasurement* of = nullptr);
// What a measured pair does in the arrangement now: with the places of its items and the polarity switches up to the top.
struct HeardPair { std::int64_t delay_us{}; bool inverted{}; };
std::optional<HeardPair> heard_pair(const Project&, const Relation&);
// Whether a track is turned over as heard, including the parents that it plays through (ADR-092, ADR-091).
bool track_inverted_as_heard(const Project&, TrackId);
// The relation of this kind between two tracks, in either direction.
const Relation* find_relation(const Project&, RelationKind, TrackId, TrackId);
// Throws missing when no script has this name.
const SavedScript& find_script(const Project&, std::string_view name);
bool same_music(const Project&, const Project&); // Equal apart from Solo.
bool any_solo(const Project&) noexcept;
Project without_solo(Project);
// Gives the tracks that both projects have the Solo of `from`.
void carry_solo(Project& to, const Project& from);
const AudioAsset* find_asset(const Project&, AudioAssetId);
// The audio item with this ID and, when asked for, the track that holds it.
const AudioRegion* find_region(const Project&, AudioRegionId, const Track** owner = nullptr);
// API-009: exact levels of a frame range of loaded audio, before fades and gains. Reads the asset's
// multi-resolution peak cache, so the cost grows with the logarithm of the range.
struct AudioLevels {
    float peak{}; // largest absolute sample; 1.0 is full scale
    float rms{};  // over all channels
    std::vector<WaveformSummary> channels;
    bool operator==(const AudioLevels&) const = default;
};
AudioLevels measure_levels(const AudioAssetContent&, std::uint64_t offset, std::uint64_t frames);
// API-010: the device's bound audio as a provider operation reads it; `missing` names an unavailable binding.
std::vector<ResolvedAudioAsset> resolve_device_audio(const Project&, const InstrumentProvider&, const DeviceState&);
// The same without the bindings whose audio is unavailable. Effects run without it (ADR-096).
std::vector<ResolvedAudioAsset> available_device_audio(const Project&, const InstrumentProvider&, const DeviceState&);
// The take gain in centi-dB that brings `peak` to `target` centi-dBFS, as Normalize Items sets it.
// Silence needs no gain and returns 0.
int normalization_take_gain(float peak, int target = 0) noexcept;
// ADR-091: a track whose output is its parent plays through it, with the parent's effects, fader and pan.
inline bool plays_into_parent(const Track& track) noexcept {
    return track.parent.value != 0 && track.output.value == track.parent.value;
}
// What a track gives to the mix besides its fader, following the parents that it plays through.
struct TrackAudibility {
    bool carries{};   // Other tracks play through it.
    bool muted{};     // By its own switch or by that of a parent.
    bool soloed_out{};// Solo elsewhere silences it.
    bool passes{};    // Solo of a child keeps it open, only for what plays through it.
};
std::vector<TrackAudibility> track_audibility(const Project&); // In the order of the tracks.
// The track's send to this group, or null.
const Send* find_send(const Track&, GroupId) noexcept;
const KeptAudio* find_kept_audio(const Project&, VariantId) noexcept;
bool uses_audio_asset(const Project&, AudioAssetId) noexcept;
// The sound that a channel has now. Throws for a channel that does not exist.
SoundContent sound_of(const Project&, std::uint64_t channel);
// Track and group IDs in an order where every channel follows the channels it hears through its input or
// through a key. Empty when no insert has a key and no track plays through its parent. Throws when a key closes a loop.
std::vector<std::uint64_t> keyed_channel_order(const Project&);
// Tracks and then groups that effects on a channel may use as a key without closing a loop. Zero is the master.
std::vector<std::uint64_t> key_sources(const Project&, std::uint64_t channel);
const MidiSource* find_source(const Project&, SourceId);
MidiSource* find_source(Project&, SourceId);
const MidiSource& source_of(const Project&, const MidiClip&);
// Clips, pattern lanes and clips of versions that wait.
std::size_t source_uses(const Project&, SourceId);
const Pattern* find_pattern(const Project&, PatternId);
// The section with exactly this name. Throws missing when there is none, and invalid when the name is
// ambiguous or belongs to a point marker, which spans no time.
const Marker& find_section(const Project&, std::string_view name);
// Range of an automation target, or nothing when the channel has no such parameter.
// The structural range of a lane. Inserts and instruments accept any bounded value here; the provider's descriptor narrows it.
std::optional<std::pair<int, int>> automation_range(const std::vector<Insert>& chain, bool track, const Automation&);
// Value of a lane at a tick: straight or bent between breakpoints, held before the first and after the last.
// `scale`, `low` and `high` describe a device parameter, whose values divide along its scale.
double automation_value(const Automation&, Tick, ParameterScale scale = ParameterScale::linear, double low = 0, double high = 1) noexcept;
// Project tick just past the last frame of the region under the project's tempo map.
Tick region_end(const Project&, const AudioRegion&);
// The tick where the snap point lands, or the start of a region without one.
Tick region_anchor(const Project&, const AudioRegion&);
// The start that puts the snap point on `at`. Throws when the region would begin before the project.
Tick start_for_anchor(const Project&, const AudioRegion&, Tick at);

} // namespace kj
