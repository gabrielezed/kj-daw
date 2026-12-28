#include <kj/native/reference_sine.hpp>
#include <cmath>
#include <numbers>

namespace kj::native {
namespace {
struct Tone { std::uint64_t length; double angle, level; unsigned fade; };

void add(const Tone& tone, const void*, std::uint64_t offset, std::span<float> output) noexcept {
    for (auto& sample : output) {
        const auto ramp = std::min<std::uint64_t>({offset, tone.length - offset - 1, tone.fade});
        sample += static_cast<float>(std::sin(tone.angle * static_cast<double>(offset)) * tone.level *
                                     (static_cast<double>(ramp) / tone.fade));
        ++offset;
    }
}

void live_add(const Tone& tone, const void*, const NoteModulation& modulation, std::uint64_t offset,
              std::span<float> output, std::span<float>) noexcept {
    for (auto& sample : output) {
        const auto moved = modulation.at(offset);
        const auto ramp = std::min<std::uint64_t>({offset, tone.length - offset - 1, tone.fade});
        sample += static_cast<float>(std::sin(tone.angle * moved.travel) * tone.level * moved.gain *
                                     (static_cast<double>(ramp) / tone.fade));
        ++offset;
    }
}

PreparedNote prepare(NoteRequest note, double peak) {
    const auto hz = 440.0 * std::exp2((static_cast<double>(note.pitch) - 69) / 12);
    if (hz >= note.rate / 2.0) return {};
    if (note.modulation.live) {
        const auto fade = std::max(1u, note.rate / 200);
        const auto end = note.held_frames + fade + 1;
        return PreparedNote::make_modulated<Tone, live_add>(end,
            {end, 2 * std::numbers::pi * hz / note.rate, peak * note.velocity / 127, fade}, {}, note.modulation, false);
    }
    return PreparedNote::make<Tone, add>(note.held_frames, {note.held_frames,
        2 * std::numbers::pi * hz / note.rate, peak * note.velocity / 127, std::max(1u, note.rate / 200)});
}

PreparedNote production(NoteRequest note) { return prepare(note, 0.18); }
PreparedNote audition(NoteRequest note) { return prepare(note, 0.13); }
PreparedInstrument prepare_instrument(const DeviceState&, unsigned) {
    return {{}, [](const void*, NoteRequest note) { return production(note); }};
}
void validate(const DeviceState& state) {
    if (!state.opaque.empty()) throw Error(ErrorCode::invalid, "Reference Sine has no opaque state");
}
}

const InstrumentProvider& reference_sine() {
    static const InstrumentProvider provider = [] {
        InstrumentProvider result{"kj.reference-sine", "Reference Sine", 1, {}, prepare_instrument, validate};
        result.written_pitch = [](const DeviceState&) { return true; };
        return result;
    }();
    return provider;
}

HistoricalInstrument historical_sine() {
    return {reference_sine().id, 13.0f / 18.0f, production, audition};
}
}
