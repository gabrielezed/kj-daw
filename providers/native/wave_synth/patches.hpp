#pragma once

#include "user_waves.hpp"

#include <span>
#include <string_view>

namespace kj::native::wave_synth_detail {

struct FactoryPatchValue {
    std::string_view id;
    double value; // Physical value, choice or switch
};

// A complete sound. Parameters that `values` does not name take their defaults, and a patch without `waves` uses the
// built-in ones, so nothing of the previous sound remains.
struct FactoryPatch {
    std::string_view name;
    std::span<const FactoryPatchValue> values;
    UserWaveBank (*waves)(){};
};

std::span<const FactoryPatch> factory_patches() noexcept;
DeviceState factory_patch_state(const DeviceState& base, const FactoryPatch& patch);

// The choices and the operation body of `load-patch`.
std::span<const ParameterDescriptor> load_patch_arguments() noexcept;
DeviceState load_patch(const DeviceOperationContext& context);

} // namespace kj::native::wave_synth_detail
