#pragma once

#include <kj/project.hpp>

#include <deque>
#include <optional>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <variant>

namespace kj {

struct SetTempo { unsigned milli_bpm; };
struct AddTempoPoint { Tick start; unsigned milli_bpm; };
struct EditTempoPoint { TempoPointId point; unsigned milli_bpm; };
struct MoveTempoPoint { TempoPointId point; Tick start; };
struct RemoveTempoPoint { TempoPointId point; };
struct SetTempoRamp { TempoPointId point; bool ramp; };
struct AddMeterPoint { Tick start; Meter meter; };
struct EditMeterPoint { MeterPointId point; Meter meter; };
struct MoveMeterPoint { MeterPointId point; Tick start; };
struct RemoveMeterPoint { MeterPointId point; };
struct AddMarker { std::string name; Tick start, length; };
struct RenameMarker { MarkerId marker; std::string name; };
struct MoveMarker { MarkerId marker; Tick start; };
struct ResizeMarker { MarkerId marker; Tick length; };
struct RemoveMarker { MarkerId marker; };
struct SetMidiOutput { TrackId track; MidiOutputRoute route; };
struct SetMidiInput { TrackId track; MidiRoute route; };
struct SetTrackRole { TrackId track; TrackRole role; };
struct AddRelation { RelationKind kind; TrackId from, to; RelationState state; RelationAuthor author; std::string note; };
struct SetRelationState { RelationId relation; RelationState state; };
struct SetRelationNote { RelationId relation; std::string note; };
struct MeasureRelation { RelationId relation; };
struct RemoveRelation { RelationId relation; };
struct AddScript { std::string name, source, arguments; std::uint64_t seed{}; };
struct RenameScript { ScriptId script; std::string name; };
struct SetScriptSource { ScriptId script; std::string source; };
struct AppendScriptSource { ScriptId script; std::string source; };
struct SetScriptArguments { ScriptId script; std::string arguments; std::uint64_t seed{}; };
struct SetScriptResults { ScriptId script; SavedScript::Results results; };
struct RemoveScript { ScriptId script; };
// VARIANT-001 (ADR-118). A length of zero reaches the end of the song. An empty name becomes "Variant 2" and so on.
// No track stands for every track and the pattern row (ADR-135). ID zero is the pattern row.
struct TryVariant { std::vector<TrackId> tracks; Tick start, length; std::string name; };
struct SelectVariant { std::vector<TrackId> tracks; Tick start, length; VariantId variant; }; // ID zero is Original.
// ADR-128: the sound of channels, where zero is the master. No channels are all of them. An empty name becomes "Sound 2",
// or "Mix 2" for several channels.
struct TrySound { std::vector<std::uint64_t> channels; std::string name; };
struct SelectSound { std::vector<std::uint64_t> channels; VariantId variant; }; // ID zero is Original.
// ADR-134: this asset is the sound of a version as it was at this time, in seconds since 1970. It replaces an earlier one.
struct KeepAudio { VariantId variant; AudioAssetId asset; std::uint64_t time; };
struct ForgetAudio { VariantId variant; }; // The asset stays in the project.
// ADR-133: gives a version that waits these settings of the sound that plays. sound_settings.hpp names them.
struct SendSoundSettings { std::uint64_t channel; VariantId variant; std::vector<std::string> settings; };
struct RenameVariant { VariantId variant; std::string name; };
struct SetVariantColour { VariantId variant; std::uint32_t colour; };
struct PutAwayVariant { VariantId variant; bool away; };
struct RemoveVariant { VariantId variant; };
struct AddTrack { std::string name; };
struct AddChildTrack { TrackId parent; std::string name; };
struct SetTrackParent { TrackId track, parent; };
struct SetTrackAudio { TrackId track; AudioAssetId asset; Tick start; };
// Places the track and its subtree at a sibling position below parent (zero for the top level).
struct MoveTrack { TrackId track; TrackId parent; std::size_t position; };
struct SplitClip { ClipId clip; Tick at; };
struct AddAudioRegion { TrackId track; AudioAssetId asset; Tick start; std::uint64_t offset, frames; };
struct MoveAudioRegion { AudioRegionId region; TrackId track; Tick start; };
struct TrimAudioRegion { AudioRegionId region; Tick start; std::uint64_t offset, frames; };
struct SplitAudioRegion { AudioRegionId region; Tick at; };
struct RemoveAudioRegion { AudioRegionId region; };
struct SetRegionFades { AudioRegionId region; std::uint64_t fade_in, fade_out; };
struct SetRegionProperties { AudioRegionId region; int gain; bool muted, reversed; std::uint32_t colour; };
// Played length in millionths of the source length, and pitch in cents, independent of each other (ADR-057).
struct SetRegionTimePitch { AudioRegionId region; std::uint32_t stretch; int pitch; };
// Both at once, as on tape: a lower pitch lasts longer.
struct SetRegionSpeed { AudioRegionId region; int pitch; };
struct SetRegionGroup { AudioRegionId region; std::uint32_t group; };
// The source frames that play before the item's accent, 0 for none (ADR-097).
struct SetRegionSnap { AudioRegionId region; std::uint64_t snap; };
// An item with everything about it in one step. `at` is where its snap point lands, or its start without one.
struct PlaceAudioRegion {
    TrackId track; AudioAssetId asset; Tick at; std::uint64_t offset, frames;
    std::uint64_t snap{};
    std::uint32_t stretch{unit_stretch};
    int pitch{};
    std::uint64_t fade_in{}, fade_out{};
    int gain{};
    bool reversed{};
};
// Moves an item, or a copy with every property except the item group, so that its snap point lands on `at`.
struct AlignAudioRegion { AudioRegionId region; TrackId track; Tick at; };
struct DuplicateAudioRegion { AudioRegionId region; TrackId track; Tick at; };
// `count` copies after the item, `step` apart. Each adds `pitch` and `gain` to the one before it.
struct RepeatAudioRegion { AudioRegionId region; std::uint32_t count; Tick step; int pitch{}, gain{}; };
// ADR-098: a track right after the item's, with an instrument that plays the item, or part of it, from the same recording.
// Offset and frames are source frames; no frames means the whole item.
struct AddInstrumentFromItem { AudioRegionId region; std::string type; std::uint64_t offset{}, frames{}; bool slices{}; };
struct SetTakeGain { AudioRegionId region; int gain; };
// Adds an alternate take after the existing ones; it becomes active when `select` is set.
struct AddTake { AudioRegionId region; AudioAssetId asset; std::uint64_t offset; bool select; };
// Makes take `index` (0-based, in take order) active.
struct SelectTake { AudioRegionId region; std::uint32_t index; };
// Removes take `index`; with `others` set, removes every take except the active one instead.
struct RemoveTake { AudioRegionId region; std::uint32_t index; bool others; };
// API-007: renders items of one track into one new immutable asset and replaces them with one item
// that plays it from the earliest item start. Needs MediaServices::glue (ADR-038).
struct GlueAudioRegions { std::vector<AudioRegionId> regions; };
// API-010 (ADR-036): runs a provider-declared mutation on a track instrument or a processor insert.
// Arguments are complete and in declaration order once decoded.
struct InvokeDeviceOperation { TrackId track; std::string operation; std::string arguments; };
struct InvokeInsertOperation { std::uint64_t channel; SlotId slot; std::string operation; std::string arguments; };
struct RenameTrack { TrackId track; std::string name; };
struct RemoveTrack { TrackId track; };
struct AssignInstrument { TrackId track; std::string type; };
// Leaves the track without an instrument (audio_only_type); assign-instrument restores one.
struct RemoveInstrument { TrackId track; };
struct CheckpointDeviceState { TrackId track; DeviceState state; };
// ADR-079: replaces the device's state with a preset of the same device type, overrides included. The sounds
// that the preset keeps are bound too, from the project or the library (ADR-121). Other bound audio stays.
struct ApplyDevicePreset { TrackId track; std::string preset; };
struct ApplyInsertPreset { std::uint64_t channel; SlotId slot; std::string preset; };
// A quantity replaces `value` and resolves through the parameter's descriptor when the command applies (ADR-053).
struct SetDeviceParameter {
    TrackId track;
    std::string parameter;
    ParameterValue value;
    std::string expected_type{};
    std::optional<ParameterQuantity> quantity{};
};
struct ResetDeviceParameters { TrackId track; };
struct SetTrackGain { TrackId track; int gain; };
struct SetTrackPan { TrackId track; int pan; };
struct SetTrackMute { TrackId track; bool mute; };
struct SetTrackPolarity { TrackId track; bool inverted; };
// ADR-154: moves the source windows of all plain items of a track in the range so that their sound moves by
// shiftFrames (positive later, negative earlier) at the recordings' sample rate, without changing the format.
struct AlignTrackPhase { TrackId track, reference; Tick start, end; int shift_frames{}; };
// Lost edge material is accepted only when its peak stays at or below this level; a louder attack refuses the move.
inline constexpr double align_loss_peak_limit_dbfs = -40.0;
// What one align command cut away, so previews, agents and the panel can state the cost before applying it.
struct AlignTrackPhaseReport {
    TrackId track;
    std::uint64_t regions{};
    std::uint64_t lost_start_frames{};
    std::uint64_t lost_end_frames{};
    double lost_peak_dbfs{-120.0};
    bool operator==(const AlignTrackPhaseReport&) const = default;
};
struct SetTrackInput { TrackId track; TrackInput input; };
// Listening state (ADR-073): a batch of only these keeps the revision and adds no undo step.
struct SetTrackSolo { TrackId track; bool solo; };
struct AddGroup { std::string name; };
struct RemoveGroup { GroupId group; };
struct SetGroupGain { GroupId group; int gain; };
struct SetOutput { TrackId track; GroupId destination; };
// ADR-076: the single send of older clients. Sets the level of the track's send to the group, or moves its only send there,
// or adds the first one. Destination zero removes the only send. Refused when the track has several and none goes there.
struct SetSend { TrackId track; GroupId destination; int gain; };
struct AddSend { TrackId track; GroupId destination; int gain; bool pre; };
struct RemoveSend { SendId send; };
struct SetSendGain { SendId send; int gain; };
struct SetSendDestination { SendId send; GroupId destination; };
struct SetSendPre { SendId send; bool pre; };
struct SetSendEnabled { SendId send; bool enabled; };
struct AddInsert { std::uint64_t channel; std::string type; int value; };
struct RemoveInsert { std::uint64_t channel; SlotId slot; };
struct MoveInsert { std::uint64_t channel; SlotId slot; unsigned position; };
struct BypassInsert { std::uint64_t channel; SlotId slot; bool bypass; };
struct BypassEffects { std::uint64_t channel; bool bypass; }; // The whole chain. The switch of each insert stays (ADR-104).
struct SetInsert { std::uint64_t channel; SlotId slot; int value; };
struct SetInsertKey { std::uint64_t channel; SlotId slot; InsertKey key; }; // Key channel zero removes the key.
struct BindInsertAudio { std::uint64_t channel; SlotId slot; std::string binding; AudioAssetId asset; }; // Asset zero clears.
struct SetInsertNotes { std::uint64_t channel; SlotId slot; TrackId source; }; // Source zero is the insert's own track.
// ADR-105: words about the settings of a device as they are now. An empty text removes them. `outdated` says that the
// settings may have changed since, as when a label is copied from another version of the project.
struct SetInsertLabel { std::uint64_t channel; SlotId slot; std::string text; bool outdated{}; };
struct SetDeviceLabel { TrackId track; std::string text; bool outdated{}; };
struct SetInsertParameter {
    std::uint64_t channel;
    SlotId slot;
    std::string parameter;
    ParameterValue value;
    std::optional<ParameterQuantity> quantity{};
};
struct CheckpointInsertState { std::uint64_t channel; SlotId slot; DeviceState state; };
struct SetMasterGain { int gain; };
// Replaces one automation lane of a channel (0 master, a group or a track). No points removes it.
// Replaces the value of the point at `index` when the command applies (ADR-053).
struct AutomationQuantity { std::size_t index; ParameterQuantity quantity; };
struct SetAutomation {
    std::uint64_t channel;
    SlotId slot;
    std::string parameter;
    std::vector<AutomationPoint> points;
    std::vector<AutomationQuantity> quantities{};
};
// Adds or updates breakpoints in one lane without removing other ticks; creates the lane when absent.
struct AddAutomationPoints {
    std::uint64_t channel;
    SlotId slot;
    std::string parameter;
    std::vector<AutomationPoint> points;
    std::vector<AutomationQuantity> quantities{};
};
// Replaces breakpoints in the half-open tick range [start, end) of one lane; empty points clear the range and remove an empty lane.
struct ReplaceAutomationRange {
    std::uint64_t channel;
    SlotId slot;
    std::string parameter;
    Tick start, end;
    std::vector<AutomationPoint> points;
    std::vector<AutomationQuantity> quantities{};
};
// Removes breakpoints in the half-open tick range [start, end) of one lane; removes the lane when no points remain.
// Writes the lane's shape between start and end `times` more times, right after end.
struct RepeatAutomationRange { std::uint64_t channel; SlotId slot; std::string parameter; Tick start, end; std::uint32_t times; };
struct RemoveAutomationRange { std::uint64_t channel; SlotId slot; std::string parameter; Tick start, end; };
// ADR-058: replaces one MIDI control lane of a source, in ticks from its start. No points removes it.
struct SetSourceControl { SourceId source; unsigned control; std::vector<AutomationPoint> points; std::vector<AutomationQuantity> quantities{}; };
// Replaces the points in [start, end) of one control lane; removes the lane when no points remain.
struct ReplaceSourceControlRange {
    SourceId source;
    unsigned control;
    Tick start, end;
    std::vector<AutomationPoint> points;
    std::vector<AutomationQuantity> quantities{};
};
struct AdmitAudioAsset { std::string name; std::shared_ptr<const AudioAssetContent> content; };
// ADR-115: copies a sound of the user's library into the project. Needs MediaServices::library. Without a name it keeps
// the one of the library.
struct AddLibrarySound { std::string sound; std::string name{}; };
struct ReattachAudioAsset { AudioAssetId asset; std::shared_ptr<const AudioAssetContent> content; };
struct RenameAudioAsset { AudioAssetId asset; std::string name; };
// ADR-063: the confirmed tempo of a recording. Unset, KJ only proposes one.
struct SetAssetTempo { AudioAssetId asset; AssetTempo tempo; };
struct ClearAssetTempo { AudioAssetId asset; };
struct RemoveAudioAsset { AudioAssetId asset; };
struct BindDeviceAudio { TrackId track; std::string binding; AudioAssetId asset; };
struct AddClip { TrackId track; std::string name; Tick start; Tick length; };
struct MoveClip { ClipId clip; TrackId track; Tick start; };
struct RemoveClip { ClipId clip; };
struct RenameClip { ClipId clip; std::string name; };
struct ResizeClip { ClipId clip; Tick length; };
struct DuplicateClip { ClipId clip; TrackId track; Tick start; };
struct AddSource { std::string name; Tick length; };
struct RenameSource { SourceId source; std::string name; };
struct ResizeSource { SourceId source; Tick length; };
struct DuplicateSource { SourceId source; std::string name; };
struct RemoveSource { SourceId source; };
// Removes every MIDI source that no clip or pattern lane references; tracks.remove and clips.remove keep sources.
struct RemoveUnusedSources {};
struct PlaceSource { SourceId source; TrackId track; std::string name; Tick start; };
struct DuplicateLinked { ClipId clip; TrackId track; Tick start; };
struct MakeUnique { ClipId clip; };
struct RebindClip { ClipId clip; SourceId source; };
struct AddPattern { std::string name; Tick length; };
struct RenamePattern { PatternId pattern; std::string name; };
struct ResizePattern { PatternId pattern; Tick length; };
struct DuplicatePattern { PatternId pattern; std::string name; };
struct RemovePattern { PatternId pattern; };
struct AddPatternLane { PatternId pattern; TrackId track; std::string name; SourceId source{}; };
struct RenamePatternLane { PatternId pattern; PatternLaneId lane; std::string name; };
struct BindPatternLane { PatternId pattern; PatternLaneId lane; TrackId track; };
struct ReorderPatternLane { PatternId pattern; PatternLaneId lane; std::size_t position; };
struct RemovePatternLane { PatternId pattern; PatternLaneId lane; };
struct PlacePattern { PatternId pattern; Tick start; };
struct MovePatternPlacement { PatternPlacementId placement; Tick start; };
struct DuplicatePatternPlacement { PatternPlacementId placement; Tick start; bool independent; };
struct MakePatternUnique { PatternPlacementId placement; };
struct RemovePatternPlacement { PatternPlacementId placement; };
template<class Owner> struct InsertNote { Owner owner; NoteData note; };
template<class Owner> struct InsertNotes { Owner owner; std::vector<NoteData> notes; };
template<class Owner> struct ReplaceNotes { Owner owner; std::vector<NoteData> notes; };
using AddNote = InsertNote<ClipId>;
using AddSourceNote = InsertNote<SourceId>;
using AddNotes = InsertNotes<ClipId>;
using AddSourceNotes = InsertNotes<SourceId>;
using ReplaceClipNotes = ReplaceNotes<ClipId>;
using ReplaceSourceNotes = ReplaceNotes<SourceId>;
struct EditNote { NoteId note; NoteData replacement; };
struct RemoveNote { NoteId note; };
template<class Owner> struct ShiftNotes { Owner owner; Tick offset; int semitones; std::vector<NoteId> notes; };
template<class Owner> struct SnapNotes { Owner owner; Tick step; std::vector<NoteId> notes; };
template<class Owner> struct CopyNotes { Owner owner; std::vector<NoteId> notes; };
using MoveNotes = ShiftNotes<ClipId>;
using QuantizeNotes = SnapNotes<ClipId>;
using DuplicateNotes = CopyNotes<ClipId>;
using MoveSourceNotes = ShiftNotes<SourceId>;
using QuantizeSourceNotes = SnapNotes<SourceId>;
using DuplicateSourceNotes = CopyNotes<SourceId>;

using CommandVariant = std::variant<SetTempo, AddTrack, AddChildTrack, SetTrackParent, SetTrackAudio, RenameTrack, RemoveTrack, AddClip, MoveClip,
                             RemoveClip, AddNote, AddNotes, ReplaceClipNotes, EditNote, RemoveNote, RenameClip, ResizeClip, DuplicateClip,
                             MoveNotes, QuantizeNotes, DuplicateNotes, AddSource, RenameSource, ResizeSource,
                             DuplicateSource, RemoveSource, RemoveUnusedSources, PlaceSource, DuplicateLinked, MakeUnique, RebindClip,
                             AddSourceNote, AddSourceNotes, ReplaceSourceNotes, MoveSourceNotes, QuantizeSourceNotes, DuplicateSourceNotes,
                             AddTempoPoint, EditTempoPoint, MoveTempoPoint, RemoveTempoPoint, SetTempoRamp,
                             AddMeterPoint, EditMeterPoint, MoveMeterPoint, RemoveMeterPoint,
                             AssignInstrument, RemoveInstrument, SetDeviceParameter, CheckpointDeviceState, SetTrackGain, SetTrackPan,
                             SetTrackMute, SetTrackSolo, SetTrackPolarity, AlignTrackPhase, SetTrackInput, SetMasterGain, ResetDeviceParameters,
                             AdmitAudioAsset, AddLibrarySound, RenameAudioAsset, SetAssetTempo, ClearAssetTempo, RemoveAudioAsset, BindDeviceAudio, ReattachAudioAsset,
                             AddPattern, RenamePattern, ResizePattern, DuplicatePattern, RemovePattern,
                             AddPatternLane, RenamePatternLane, BindPatternLane, ReorderPatternLane, RemovePatternLane,
                             PlacePattern, MovePatternPlacement, DuplicatePatternPlacement, MakePatternUnique,
                             RemovePatternPlacement,
                             AddGroup, RemoveGroup, SetGroupGain, SetOutput, SetSend, AddSend, RemoveSend, SetSendGain, SetSendDestination, SetSendPre,
                             SetSendEnabled, AddInsert, RemoveInsert, MoveInsert, BypassInsert, BypassEffects, SetInsert, SetInsertKey, SetInsertNotes, BindInsertAudio,
                             MoveTrack, SplitClip, AddAudioRegion, MoveAudioRegion, TrimAudioRegion, SplitAudioRegion,
                             RemoveAudioRegion, SetInsertParameter, CheckpointInsertState, SetAutomation, AddAutomationPoints,
                             ReplaceAutomationRange, RemoveAutomationRange, RepeatAutomationRange, SetSourceControl, ReplaceSourceControlRange, SetRegionFades, SetRegionProperties, SetRegionTimePitch, SetRegionSpeed,
                             SetRegionGroup, SetTakeGain, AddTake, SelectTake, RemoveTake, GlueAudioRegions,
                             SetRegionSnap, PlaceAudioRegion, AlignAudioRegion, DuplicateAudioRegion, RepeatAudioRegion,
                             AddInstrumentFromItem,
                             InvokeDeviceOperation, InvokeInsertOperation, ApplyDevicePreset, ApplyInsertPreset, SetDeviceLabel, SetInsertLabel,
                             AddMarker, RenameMarker, MoveMarker, ResizeMarker, RemoveMarker,
                             SetMidiInput, SetMidiOutput, SetTrackRole, AddRelation, SetRelationState, SetRelationNote, MeasureRelation, RemoveRelation,
                             AddScript, RenameScript, SetScriptSource, AppendScriptSource, SetScriptArguments, SetScriptResults, RemoveScript,
                             TryVariant, SelectVariant, RenameVariant, SetVariantColour, PutAwayVariant, RemoveVariant,
                             TrySound, SelectSound, SendSoundSettings, KeepAudio, ForgetAudio>;

// Copying, moving and destroying are compiled once, in session.cpp. In every file that holds a command they cost
// hundreds of megabytes of symbols, because the name of each step of the variant lists all the types after it.
struct Command : CommandVariant {
    using CommandVariant::CommandVariant;
    Command(const Command&);
    Command(Command&&) noexcept;
    Command& operator=(const Command&);
    Command& operator=(Command&&) noexcept;
    ~Command();
};
using Revision = std::uint64_t;

inline constexpr std::size_t max_batch = 1024;
inline constexpr std::size_t max_bulk_notes = 8192;
inline constexpr std::size_t max_library_sounds = 64; // In one batch. Each one reads a file.
inline constexpr std::size_t max_measurements = 64; // Of relations in one batch. Each one reads audio.
// Undo depth. Beyond history_floor entries, older ones also yield to the estimated memory budget.
inline constexpr std::size_t history_capacity = 128, history_floor = 32;
inline constexpr std::size_t history_budget_bytes = 256 * 1024 * 1024;
inline constexpr std::size_t past_capacity = 64; // Earlier revisions that `past` can still answer for.
inline constexpr std::size_t max_step_name_bytes = 64;

// What one transaction may hold. A caller sets its own: live clients send small batches, a script records a long one.
struct BatchLimits {
    std::size_t created{std::numeric_limits<std::size_t>::max()};
    std::size_t commands{max_batch};
    BatchLimits() = default;
    BatchLimits(std::size_t created, std::size_t commands = max_batch) : created(created), commands(commands) {}
};

struct Snapshot {
    Revision revision;
    std::shared_ptr<const Project> project;
};

struct EditResult {
    Snapshot state;
    std::vector<std::uint64_t> created;
    std::vector<SourceId> created_sources{};
    std::vector<std::uint64_t> created_timing{};
    std::vector<AudioAssetId> created_assets{};
    bool solo_changed{}; // The edit moved a Solo switch, which alone does not change the revision.
    std::vector<std::string> missing_sounds{}; // Sounds of applied presets that nobody has any more (ADR-121).
    std::vector<AlignTrackPhaseReport> alignments{}; // Edge material lost by tracks.align-phase in this edit.
};

// Undo and redo entries, oldest first. The last undo entry is the state before the current one.
// Names an undo step that several commits build. Consecutive commits with the same nonzero owner and
// name share one step until any other revision change; the next commit then starts a new step.
struct HistoryStep {
    std::uint64_t owner{};
    std::string name;
};

struct SessionHistory {
    std::vector<std::shared_ptr<const Project>> undo, redo;
};

// Where the music of a session comes from: the variant of the song, its checkpoint and the older version that is open.
// The session only carries it, so that undoing a switch can also return to the variant (HISTORY-006).
struct MusicOrigin {
    std::string variant, checkpoint, opened;
    bool operator==(const MusicOrigin&) const = default;
};

// Derived media for commands that create audio from immutable project audio (ADR-038). The commands module
// stays free of audio and media dependencies: a composition root supplies the implementation.
struct DerivedAudio {
    Tick start;
    std::shared_ptr<const AudioAssetContent> content;
};
struct LibraryAudio {
    std::string name;
    std::shared_ptr<const AudioAssetContent> content;
};
struct MediaServices {
    // Renders the items, as the arrangement plays them, into new content that starts at `start`.
    // Pure and bounded: reads only the supplied project and its loaded audio.
    std::function<DerivedAudio(const Project&, std::span<const AudioRegion>)> glue;
    // Compares the two recordings over the range where they play together (ADR-093). Pure and bounded.
    std::function<PairMeasurement(const Project&, const PlacedPair&)> measure{};
    // Reads and decodes one sound of the user's library (ADR-115).
    std::function<LibraryAudio(std::string_view sound)> library{};
};
inline const MediaServices no_media_services{};


// Moves processor inserts stored with an older provider schema, and their automation, to the registered
// one. Sessions do this on open and on every edit; other readers of a file call it after loading (ADR-053).
bool upgrade_effects(Project&, const DeviceCatalog&);
bool upgrade_effects(std::vector<Insert>&, std::vector<Automation>&, const DeviceCatalog&); // Of one channel.

// A private copy of a project that takes one command at a time, for a caller that reads its own changes between edits.
// The recorded commands, committed on the same base, give the same project and the same IDs. Not thread-safe.
class Candidate {
public:
    Candidate(Snapshot base, const DeviceCatalog& devices, const MediaServices& media = no_media_services, BatchLimits limits = {});
    ~Candidate();
    Candidate(Candidate&&) noexcept;
    Candidate& operator=(Candidate&&) noexcept;

    struct Created {
        std::vector<std::uint64_t> entities, sources, timing, assets; // The first of its kind is the main result.
        std::vector<std::string> missing_sounds{};
    };
    // Applies and records one command. A command that throws leaves the candidate as it was.
    Created apply(Command command);
    // The project as a batch of the recorded commands would leave it, before validation, so it can also show a state
    // that a commit refuses. Valid until the next call.
    const Project& project();
    // Throws what a commit would throw for the rules that are only checked at the end of a batch.
    void check() const;
    EditResult result() const;
    const std::vector<Command>& commands() const noexcept { return commands_; }
    const Snapshot& base() const noexcept { return base_; }

private:
    struct Draft;
    void restart();
    Snapshot base_;
    const DeviceCatalog* devices_;
    const MediaServices* media_;
    BatchLimits limits_;
    std::vector<Command> commands_;
    std::unique_ptr<Draft> draft_;
    std::shared_ptr<const Project> settled_; // Set while the draft differs from what a batch would leave.
};

class Session {
public:
    explicit Session(Project project, const DeviceCatalog& devices = empty_device_catalog,
                     const MediaServices& media = no_media_services);
    Snapshot snapshot() const;
    bool can_undo() const;
    bool can_redo() const;
    EditResult preview(Revision base, std::span<const Command> commands,
                       BatchLimits limits = {}) const;
    EditResult commit(Revision base, std::span<const Command> commands,
                      BatchLimits limits = {});
    // Commits into the caller's open named step, or opens it. The name is 1 to 64 UTF-8 bytes.
    EditResult commit(Revision base, std::span<const Command> commands, BatchLimits limits, const HistoryStep& step);
    // Name of the step that undo or redo would move, empty when there is none or it is unnamed.
    std::string step_name(bool redo) const;
    // Commits as part of the latest undo step, for an edit made of dependent batches.
    EditResult amend(Revision base, std::span<const Command> commands,
                     BatchLimits limits = {});
    // Puts other music in place of all of it as one undo step. New entities never reuse an ID of either.
    // `here` is the origin that undoing the step returns to.
    EditResult replace(Revision base, Project music, const MusicOrigin& here, const std::string& name);
    // A step that replaced the music needs `here`, the origin of the current music.
    Snapshot undo(Revision base, const MusicOrigin& here = {});
    Snapshot redo(Revision base, const MusicOrigin& here = {});
    // The origin that undo or redo would return to. None when the step stays in the same music.
    std::optional<MusicOrigin> step_origin(bool redo) const;
    void rename_origin(const std::string& variant, const std::string& to);
    void forget_origins(); // The steps stay. Their variants belong to another file.
    // The project as it was at a revision of this session, or null when it is no longer held (ADR-073).
    std::shared_ptr<const Project> past(Revision revision) const;
    // The steps to save. Those behind a switch of variant are left out, because their music belongs to another variant.
    SessionHistory history() const;
    // Installs saved undo and redo entries, for example after reopening a project. Invalid entries are rejected.
    void restore_history(const SessionHistory& history);

private:
    void check_base(Revision base) const;
    EditResult prepare(std::span<const Command> commands, BatchLimits limits) const;
    // One step: the project on its far side, its name and its estimated memory.
    struct Entry {
        std::shared_ptr<const Project> project;
        std::string name;
        std::size_t bytes{};
        std::optional<MusicOrigin> origin{}; // Only of a step that replaced the music.
    };
    using Steps = std::deque<Entry>;
    // Makes a newer revision current. The one it replaces stays readable.
    void advance(const Snapshot& next);
    static void remember(Steps& steps, std::shared_ptr<const Project> project, std::string name = {},
                         std::optional<MusicOrigin> origin = {});
    Snapshot restore(Revision base, Steps& source, Steps& destination, const MusicOrigin& here);

    const DeviceCatalog& devices_;
    const MediaServices& media_;
    mutable std::mutex mutex_;
    Snapshot state_;
    Steps undo_, redo_;
    Steps past_; // Consecutive earlier revisions, the last one just before the current. Mostly shared with undo.
    // The open named step: it accepts commits only while its last revision is current.
    std::uint64_t open_owner_{};
    Revision open_revision_{};
};

// What a render hears of a project that these commands made: the music, and of the Solo switches only those that the
// commands themselves set (ADR-073).
std::shared_ptr<const Project> heard_project(std::shared_ptr<const Project>, std::span<const Command> = {});

} // namespace kj
