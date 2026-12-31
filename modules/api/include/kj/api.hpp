#pragma once

#include <kj/session.hpp>
#include <kj/value.hpp>

#include <functional>
#include <iosfwd>
#include <map>
#include <string>
#include <string_view>

namespace kj {

inline constexpr unsigned api_version = 1;
inline constexpr std::size_t max_record_automation_points = 128;

// Durable history operations live outside the musical command batch. Each wire
// request also carries a working revision, and all except context pin the history token.
struct HistoryOperation {
    const char* name;
    const char* permission;
    const char* fields;
    bool mutation;
};
inline constexpr HistoryOperation history_operations[]{
    {"context", "history.read", "", false},
    {"checkpoints", "history.read", "offset:offset limit:limit", false},
    {"variants", "history.read", "offset:offset limit:limit", false},
    {"inspect", "history.read", "checkpoint:digest", false},
    // HISTORY-002 (ADR-041): semantic diff from a checkpoint to another checkpoint or "working".
    {"compare", "history.read", "checkpoint:digest against:target", false},
    // HISTORY-002 (ADR-042): plan bringing theirs into the working revision from a common base checkpoint.
    {"combine", "history.read", "checkpoint:digest theirs:digest take:keys", false},
    {"checkpoint", "history.checkpoint", "name:string", true},
    {"name", "history.checkpoint", "checkpoint:digest name:string", true},
    {"create", "history.manage", "name:string", true},
    {"rename", "history.manage", "name:string to:string", true},
    {"remove", "history.manage", "name:string", true},
    {"select", "history.restore", "name:string", true},
    {"open", "history.restore", "checkpoint:digest", true},
};

std::vector<Command> read_batch(std::istream& stream);
// Every registered operation. `input` declares the fields as space-separated name:type pairs. `creates` is the kind of
// entity whose ID is the main result, such as "clip" for a field of type clipId, or empty.
struct OperationInfo { std::string_view name, input, creates; };
std::vector<OperationInfo> operation_list();
// Its fields as discovery describes them: a JSON list with types, units and bounds.
void write_operation_fields(std::ostream&, const OperationInfo&);
// The same operation from typed fields, for clients without text records. Whole floats count as integers, flags are
// booleans or 0 and 1, notes and automation points are rows by position or by name, and a device value is a number in the
// unit of its parameter, a boolean or text such as "120hz". Missing, unknown and mistyped fields are errors with a fault.
Command read_command(std::string_view operation, const ValueMap& fields);
// The main result of an applied operation, or zero.
std::uint64_t main_created(std::string_view creates, const Candidate::Created&) noexcept;
// ADR-059: a record such as `$lead = tracks.add "Lead"` names what it creates, and later ID fields take `$lead`.
// The field's type picks the ID, so one name serves for a clip and for its source.
using BatchNames = std::map<std::string, std::uint64_t>;
using PreviewBatch = std::function<EditResult(std::span<const Command>)>;
struct NamedBatch {
    std::vector<Command> commands;
    BatchNames names; // The first ID each named command created.
};
bool valid_batch_name(std::string_view) noexcept;
bool batch_uses_names(std::string_view batch);
// `preview` tries commands on the project that the batch will change, without changing it.
NamedBatch read_named_batch(const std::string& batch, const PreviewBatch& preview);
void write_batch_names(std::ostream&, const BatchNames&);
// Names the command that failed while a decoded batch was applied. Other errors are returned unchanged.
Error locate_error(const Error&, std::span<const Command>);
enum class Discovery { legacy, timing, production, devices, assets, patterns, routing };
// Without a budget every device is described in full. A bounded transport passes the bytes it can spend on device
// types: devices that do not fit keep their identity, with `parameterCount` and `parametersOmitted` instead of
// their parameters and operations (ADR-060). write_device_description reads those one device at a time.
inline constexpr std::size_t unlimited_device_budget = static_cast<std::size_t>(-1);
void write_discovery(std::ostream&, const DeviceCatalog& = empty_device_catalog, Discovery = Discovery::timing,
                     std::size_t device_budget = unlimited_device_budget);
void write_instrument_types(std::ostream&, const DeviceCatalog&, bool legacy = false, bool include_audio = false,
                            std::size_t device_budget = unlimited_device_budget);
// One loaded instrument or effect with its operations and a page of the parameters whose ID or label contains
// `filter`, ignoring ASCII case. A page also ends at device_page_bytes: follow nextOffset.
inline constexpr std::size_t device_page_limit = 128;
inline constexpr std::size_t device_page_bytes = 1024 * 1024;
void write_device_description(std::ostream&, const DeviceCatalog&, std::string_view type, std::size_t offset = 0,
                              std::size_t limit = device_page_limit, std::string_view filter = {});
void write_instrument_state(std::ostream&, const DeviceCatalog&, const DeviceState&, bool legacy = false,
                            bool include_audio = false);
// The stored configuration of a retained processor insert, for queries.
// `audio` lists the bindings of a device that can have them, also when none is assigned.
void write_effect_state(std::ostream&, const DeviceState&, bool audio = false);
void write_audio_asset(std::ostream&, const AudioAsset&);
// API-010: runs a provider-declared query on a track instrument (slot 0) or on a processor insert of a
// channel (0 is master) and writes {"operation","results":{id:value}}. Queries never change the project.
// `admit`, when set, sees the declared operation before it runs, so a caller can require permissions.
void write_device_query(std::ostream&, const Project&, const DeviceCatalog&, std::uint64_t channel, std::uint64_t slot,
                        std::string_view operation, std::string_view arguments,
                        const std::function<void(const DeviceOperation&)>& admit = {});
// Lists the notes of a track whose heard pitch lies outside a key and scale, using the instrument's PitchMapping or
// written_pitch contract. Reports mapped=false with a reason when the instrument has no single fixed mapping.
void write_notes_outside_key(std::ostream&, const Project&, const DeviceCatalog&, TrackId track, std::string_view key,
                             std::string_view scale, std::size_t offset = 0, std::size_t limit = device_page_limit,
                             const std::function<void(bool reads_audio)>& admit = {});
// ADR-078: the device in a track's instrument (slot 0) or in a processor insert of a channel (0 is master).
struct DeviceView {
    const InstrumentProvider* provider{}; // Never null.
    DeviceState stored, effective;
    DeviceTags tags{};
    SettingsMark mark{}; // Of the stored settings.
};
// ADR-105: `,"label":{"text",...},"preset":{"name",...}` for the tags that exist, each with `current`. When the settings
// changed since, `changed` says whether something hidden did or only what a client can read.
void write_device_tags(std::ostream&, const DeviceTags&, const SettingsMark& now);
DeviceView find_device(const Project&, const DeviceCatalog&, std::uint64_t channel, std::uint64_t slot);
// A page of the parameters whose ID or label contains `filter`, each with its current value, the text the device shows and
// where the value comes from: `explicit` in the project, `preset` inside the saved plug-in state, or `default`. `displays`
// comes from the provider's inspector and has one entry per parameter. It is empty for providers without one.
void write_device_values(std::ostream&, const DeviceView&, std::span<const ParameterDisplay> displays, std::size_t offset = 0,
                         std::size_t limit = device_page_limit, std::string_view filter = {});
// The value that shows a text, ready for devices.set-parameter and inserts.set-parameter. `match` comes from the inspector.
// Without it the descriptor states the meaning of the text.
std::size_t device_parameter_index(const InstrumentProvider&, std::string_view id);
void write_device_match(std::ostream&, const DeviceView&, std::size_t parameter, std::string_view text,
                        const ParameterMatch* match = nullptr);
// API-009: the item's source levels from its active take, before fades and gains, with the take gain that
// Normalize Items would set; null when the audio is unavailable.
void write_item_levels(std::ostream&, const Project&, const AudioRegion&);
// Every audio item of the project with its track and levels, for headless clients.
void write_project_item_levels(std::ostream&, const Project&);
void write_asset_page(std::ostream&, const Snapshot&, AudioAssetId after, std::size_t limit);
bool contains_text(std::string_view text, std::string_view part); // Ignores ASCII case.
// Writes the live-transaction receipt shape (revision, changed and created IDs) for CLI apply and preview --report.
void write_edit_receipt(std::ostream&, Revision base, const EditResult&, bool preview = false, const BatchNames* = nullptr);
// ADR-099: the same edit in few words: the created objects by kind, and only the number of notes.
void write_short_receipt(std::ostream&, Revision base, const EditResult&, bool preview = false, const BatchNames* = nullptr);

// ADR-079: presets of the user's library, all or those of one device type.
// `otherBuild` marks a preset that another build of the loaded device saved.
// The names of the sounds that a preset keeps need library.read (ADR-121), so a client without it reads `keepsSound` only.
void write_preset(std::ostream&, const PresetInfo&, const DeviceCatalog&, bool name_sounds);
void write_preset_page(std::ostream&, std::span<const PresetInfo>, const DeviceCatalog&, std::string_view type, std::uint64_t offset, std::size_t limit, bool name_sounds);

} // namespace kj
