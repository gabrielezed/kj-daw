#pragma once

#include <kj/session.hpp>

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
    {"create", "history.manage", "name:string", true},
    {"rename", "history.manage", "name:string to:string", true},
    {"remove", "history.manage", "name:string", true},
    {"select", "history.restore", "name:string", true},
    {"open", "history.restore", "checkpoint:digest", true},
};

std::vector<Command> read_batch(std::istream& stream);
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
void write_discovery(std::ostream&, const DeviceCatalog& = empty_device_catalog, Discovery = Discovery::timing);
void write_instrument_types(std::ostream&, const DeviceCatalog&, bool legacy = false, bool include_audio = false);
void write_instrument_state(std::ostream&, const DeviceCatalog&, const DeviceState&, bool legacy = false,
                            bool include_audio = false);
// `effect` selects the automation capability of processor effects instead of instruments (ADR-058).
void write_parameters(std::ostream&, const InstrumentProvider&, bool effect = false);
// The stored configuration of a retained processor insert, for queries.
void write_effect_state(std::ostream&, const DeviceState&);
void write_audio_asset(std::ostream&, const AudioAsset&);
// API-010: runs a provider-declared query on a track instrument (slot 0) or on a processor insert of a
// channel (0 is master) and writes {"operation","results":{id:value}}. Queries never change the project.
// `admit`, when set, sees the declared operation before it runs, so a caller can require permissions.
void write_device_query(std::ostream&, const Project&, const DeviceCatalog&, std::uint64_t channel, std::uint64_t slot,
                        std::string_view operation, std::string_view arguments,
                        const std::function<void(const DeviceOperation&)>& admit = {});
// API-009: the item's source levels from its active take, before fades and gains, with the take gain that
// Normalize Items would set; null when the audio is unavailable.
void write_item_levels(std::ostream&, const Project&, const AudioRegion&);
// Every audio item of the project with its track and levels, for headless clients.
void write_project_item_levels(std::ostream&, const Project&);
void write_asset_page(std::ostream&, const Snapshot&, AudioAssetId after, std::size_t limit);
// Writes the live-transaction receipt shape (revision, changed and created IDs) for CLI apply and preview --report.
void write_edit_receipt(std::ostream&, Revision base, const EditResult&, bool preview = false, const BatchNames* = nullptr);

} // namespace kj
