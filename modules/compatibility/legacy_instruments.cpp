#include <kj/legacy_instruments.hpp>

namespace kj::legacy {
namespace {
constexpr std::string_view types[]{"kj.reference-sine", "kj.poly-synth"};
constexpr std::string_view parameters[]{"waveform", "level", "attack", "decay", "sustain", "release"};
constexpr int maxima[]{3, 1000, 2000, 2000, 1000, 2000};
}

std::string_view instrument_id(unsigned ordinal) {
    if (ordinal >= std::size(types)) throw Error(ErrorCode::invalid, "Unknown historical instrument type");
    return types[ordinal];
}

std::string_view parameter_id(unsigned ordinal) {
    if (ordinal >= std::size(parameters)) throw Error(ErrorCode::invalid, "Unknown historical instrument parameter");
    return parameters[ordinal];
}

std::optional<unsigned> instrument_ordinal(std::string_view id) noexcept {
    const auto found = std::ranges::find(types, id);
    if (found == std::end(types)) return {};
    return static_cast<unsigned>(found - std::begin(types));
}

DeviceState read_instrument(Record& record) {
    const auto ordinal = record.integer<unsigned>();
    DeviceState state{std::string(instrument_id(ordinal)), 1};
    if (ordinal == 1) {
        for (std::size_t i = 0; i < std::size(parameters); ++i) {
            const auto value = record.integer<std::int32_t>();
            if (value < 0 || value > maxima[i]) throw Error(ErrorCode::invalid, "Invalid historical instrument parameter");
            state.parameters.push_back({std::string(parameters[i]), value});
        }
        std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
    }
    return state;
}
}
