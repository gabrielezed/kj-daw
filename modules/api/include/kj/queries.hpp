#pragma once

#include <kj/api.hpp>
#include <kj/item_instrument.hpp>
#include <kj/value.hpp>

#include <functional>
#include <iosfwd>
#include <optional>
#include <span>
#include <string_view>

// The reads of a project that every client shares: the live gateway, the CLI and scripts (SCRIPT-001). They answer from
// a project and the loaded devices, never from the running engine. IDs and exact counts are unsigned, ticks are signed.
namespace kj {

struct ProjectQuery {
    std::string_view kind;   // As in kj_query, such as "source_notes".
    std::string_view fields; // Space-separated name:type pairs. A trailing ? marks an optional field.
};
std::span<const ProjectQuery> project_queries();

// The rows of a list, each made on request, so that a page costs only its own rows. Borrows the project and the devices.
struct QueryRows {
    std::size_t count{};
    std::function<Value(std::size_t)> row;
    std::size_t size() const { return count; }
    Value operator[](std::size_t index) const { return row(index); }
};
// `parent` is the clip, source, pattern or track that the kind needs. `channel` keeps the automation of one track or
// group, or of the master with 0, and likewise its inserts. `filter` keeps the inserts whose type or name contains it.
QueryRows project_rows(std::string_view kind, const Project&, const DeviceCatalog&, std::uint64_t parent = 0,
                       std::optional<std::uint64_t> channel = {}, std::string_view filter = {});
ValueMap timing_position(const Project&, Tick, unsigned sample_rate);

// The complete answer to one query: a list, or a table for the kinds about one position or device. `parent` is accepted
// for the owning entity, as in kj_query. `admit` can refuse a device query before it reads audio.
Value read_project(std::string_view kind, const Project&, const DeviceCatalog&, const ValueMap& fields = {},
                   const std::function<void(const DeviceOperation&)>& admit = {});

// What tracks.add-from-item would make: type, changed parameters, root note and what the instrument leaves out (ADR-098).
Value item_instrument_value(const Project&, const DeviceCatalog&, const ItemInstrumentRequest&);

// A JSON document as a value. Whole numbers become signed integers.
Value read_json(std::string_view);

// The JSON of public clients: unsigned values are text, because their numbers are not exact.
void write_client_json(std::ostream&, const Value&);

} // namespace kj
