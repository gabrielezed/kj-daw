#pragma once

#include <kj/session.hpp>

#include <iosfwd>

namespace kj {

inline constexpr unsigned api_version = 1;

std::vector<Command> read_batch(std::istream& stream);
enum class Discovery { legacy, timing, production, devices, assets, patterns, routing };
void write_discovery(std::ostream&, const DeviceCatalog& = empty_device_catalog, Discovery = Discovery::timing);
void write_instrument_types(std::ostream&, const DeviceCatalog&, bool legacy = false, bool include_audio = false);
void write_instrument_state(std::ostream&, const DeviceCatalog&, const DeviceState&, bool legacy = false,
                            bool include_audio = false);
void write_parameters(std::ostream&, const InstrumentProvider&);
// The stored configuration of a retained processor insert, for queries.
void write_effect_state(std::ostream&, const DeviceState&);
void write_audio_asset(std::ostream&, const AudioAsset&);
void write_asset_page(std::ostream&, const Snapshot&, AudioAssetId after, std::size_t limit);

} // namespace kj
