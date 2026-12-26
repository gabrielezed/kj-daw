#pragma once

#include <kj/project.hpp>

namespace kj {

// ADR-097: which part of an audio item an instrument should play, and on which instrument type.
struct ItemInstrumentRequest {
    AudioRegionId region;
    std::string type;
    // Source frames inside the item. No frames means the whole item.
    std::uint64_t offset{}, frames{};
    bool slices{}; // One key for each hit found in the selection.
};
struct ItemInstrumentPlan {
    AudioInstrument instrument; // With the item's recording bound to it.
    std::string name;           // For the new track.
    std::uint64_t offset{}, frames{};
};

// What tracks.add-from-item puts on its new track. Reads the item's audio and changes nothing.
ItemInstrumentPlan plan_item_instrument(const Project&, const DeviceCatalog&, const ItemInstrumentRequest&);

} // namespace kj
