#include <kj/item_instrument.hpp>

#include <algorithm>

namespace kj {

ItemInstrumentPlan plan_item_instrument(const Project& project, const DeviceCatalog& devices, const ItemInstrumentRequest& request) {
    const auto* item = find_region(project, request.region);
    if (!item) throw Error(ErrorCode::missing, "Audio region does not exist");
    const auto* provider = devices.find(request.type);
    if (!provider) throw Error(ErrorCode::missing, "Instrument provider is unavailable");
    if (!provider->from_audio) throw Error(ErrorCode::invalid, "This instrument cannot be made from an audio item");
    if (request.slices && !provider->from_audio->slices) throw Error(ErrorCode::invalid, "This instrument cannot give every hit its own key");
    const auto* asset = find_asset(project, item->asset);
    if (!asset || !asset->content) throw Error(ErrorCode::missing, "Restore the audio of this item first");
    if (!request.frames && request.offset) throw Error(ErrorCode::invalid, "A selection needs its frames too. Leave out both for the whole item");
    const auto offset = request.frames ? request.offset : item->offset, frames = request.frames ? request.frames : item->frames;
    const auto item_end = item->offset + item->frames;
    if (offset < item->offset || offset >= item_end || frames > item_end - offset)
        throw Error(ErrorCode::invalid, "The selection must be inside the item, which plays source frames " + std::to_string(item->offset) +
                                            " to " + std::to_string(item_end));

    AudioSelection selection;
    selection.audio = {provider->from_audio->binding, asset->metadata.rate, asset->metadata.channels, asset->content->samples(), asset->content};
    selection.offset = offset;
    selection.frames = frames;
    selection.reversed = item->reversed;
    selection.cents = item->pitch;
    selection.decibels = (item->gain + item->take_gain) / 100.0;
    selection.silent = item->gain <= silent_gain || item->take_gain <= silent_gain;
    selection.length = static_cast<double>(item->stretch) / unit_stretch;
    selection.slices = request.slices;
    // A fade belongs to an end of the item, so only a selection that reaches that end has it.
    const auto before = item->reversed ? item_end - (offset + frames) : offset - item->offset;
    const auto after = item->frames - frames - before;
    const auto played = played_frames(frames, item->stretch);
    if (!before) selection.fade_in = std::min(item->fade_in, played);
    if (!after) selection.fade_out = std::min(item->fade_out, played - selection.fade_in);

    ItemInstrumentPlan plan{provider->from_audio->make(devices.defaults(provider->id), selection), asset->name, offset, frames};
    auto& [instrument, name, first, count] = plan;
    if ((before && item->fade_in > played_frames(before, item->stretch)) || (after && item->fade_out > played_frames(after, item->stretch)))
        instrument.left_out.push_back({"fade", "The selection cuts through a fade, so the notes start or end at full level"});
    auto& bindings = instrument.state.audio_bindings;
    std::erase_if(bindings, [&](const DeviceAudioBinding& binding) { return binding.id == provider->from_audio->binding; });
    bindings.push_back({std::string(provider->from_audio->binding), item->asset});
    std::ranges::sort(bindings, {}, &DeviceAudioBinding::id);
    instrument.state = devices.effective(instrument.state);
    return plan;
}

} // namespace kj
