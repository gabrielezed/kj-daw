#pragma once

#include <kj/devices.hpp>
#include <bit>
#include <cmath>
#include <limits>

// Same-build little-endian peers. Never map native pointers, bools, enums or dynamic
// containers. Snapshot a fixed-size message before checking any untrusted lengths.
namespace kj::vst3::isolation {
using U32 = std::uint32_t;
using U64 = std::uint64_t;
inline constexpr U32 version = 4, frames_limit = 256, event_limit = 512;
// ADR-031 budgets total serial delay separately from instrument priming.
inline constexpr U32 insert_delay_limit = 65'536;
enum class Kind : U32 { start = 1, ready, process, result, stop, capture, captured, describe, inspect, inspected };

struct Header {
    U32 protocol, kind, bytes, reserved;
    U64 sequence;
};

template<class T>
constexpr Header header(Kind kind, U64 sequence) noexcept {
    static_assert(std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>);
    static_assert(std::endian::native == std::endian::little && std::numeric_limits<float>::is_iec559);
    return {version, static_cast<U32>(kind), sizeof(T), 0, sequence};
}
template<class T>
bool framed(const T& message, Kind kind, U64 sequence) noexcept {
    const auto& h = message.head;
    return h.protocol == version && h.kind == static_cast<U32>(kind) &&
        h.bytes == sizeof(T) && !h.reserved && sequence && h.sequence == sequence;
}

// One control exchange per instance. The preset includes the binary digest.
// v2 also supports metadata-only admission and bounded sparse overrides, v4 inspection.
struct Start {
    Header head;
    U32 parent, child, rate, block, offline, instrument, preset_bytes, editor;
    std::int32_t uid;
    U32 admission, inspect; // An inspection child answers questions about one state and never plays.
    std::array<char, 32> class_id;
    std::array<std::uint8_t, device_max_opaque> preset;
};
struct Ready {
    Header head;
    U32 inputs, outputs, parameters, latency;
    std::int64_t tail;
};
inline bool valid(const Start& s) noexcept {
    const auto hex = [](auto c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    return framed(s, Kind::start, 1) && s.parent && s.child && s.parent != s.child &&
        s.rate >= 8000 && s.rate <= 384000 && s.block && s.block <= frames_limit &&
        s.offline <= 1 && s.instrument <= 1 && s.editor <= 1 && !(s.editor && s.offline) &&
        s.inspect <= 1 && !(s.inspect && (!s.offline || s.admission)) && s.admission <= 1 && (s.admission ? (!s.editor && !s.offline && s.preset_bytes == 64)
                                    : s.preset_bytes >= 64 + 56 && s.preset_bytes <= s.preset.size()) &&
        std::ranges::all_of(s.class_id, hex) && std::all_of(s.preset.begin(), s.preset.begin() + 64, hex);
}
inline bool valid(const Ready& r, const Start& s) noexcept {
    return framed(r, Kind::ready, 1) && r.inputs == (s.instrument ? 0u : 2u) && r.outputs == 2 &&
        r.parameters <= device_max_descriptors && r.latency <= (s.instrument ? frames_limit : insert_delay_limit) &&
        r.tail >= 0 &&
        r.tail <= std::int64_t{s.rate} * device_max_tail_seconds;
}

struct Event {
    U64 occurrence;
    U32 offset, pitch, velocity, flags; // Bit 0 is note-on, the rest a ProcessorEventKind.
};
struct Stereo {
    std::array<float, frames_limit> left, right;
};
struct Request {
    Header head;
    U64 frame;
    std::int64_t tick;
    U32 tempo, numerator, denominator, loop, reset, frames, count, reserved;
    Stereo pcm;
    std::array<Event, event_limit> events;
};
struct Result {
    Header head;
    U32 frames, timing_changed;
    std::int64_t completed;
    Stereo pcm;
};
static_assert(sizeof(Header) == 24 && sizeof(Event) == 24 && sizeof(Request) == 14408 &&
              sizeof(Result) == 2088 && sizeof(Start) == 262248 && sizeof(Ready) == 48);

inline float clean(float sample) noexcept {
    return std::isfinite(sample) ? std::clamp(sample, -64.f, 64.f) : 0.f;
}
inline bool valid(const Request& r, U64 sequence, U32 block, bool instrument) noexcept {
    if (!framed(r, Kind::process, sequence) || !r.frames || r.frames > block ||
        r.frames > frames_limit || r.count > event_limit || (!instrument && r.count) ||
        r.frame > static_cast<U64>(INT64_MAX) - r.frames || r.tick < 0 || r.tempo < min_tempo ||
        r.tempo > max_tempo || !r.numerator || r.numerator > 32 ||
        !r.denominator || r.denominator > 32 || (r.denominator & (r.denominator - 1)) ||
        r.loop > 1 || r.reset > 1 || r.reserved) return false;
    for (U32 i = 0; i < r.count; ++i) {
        const auto& e = r.events[i];
        if (e.offset >= r.frames || (i && e.offset < r.events[i - 1].offset) ||
            e.pitch > 127 || e.flags > 6 || (e.flags != 1 && (e.flags & 1)) || (e.flags == 1 && !e.velocity) ||
            e.velocity > (e.flags >> 1 == static_cast<U32>(ProcessorEventKind::pitch_bend) ? 16383u : 127u)) return false;
    }
    for (U32 i = 0; i < r.frames; ++i)
        if (!std::isfinite(r.pcm.left[i]) || !std::isfinite(r.pcm.right[i])) return false;
    return true;
}
inline bool receive(const Result& r, U64 sequence, std::span<float> left, std::span<float> right) noexcept {
    if (!framed(r, Kind::result, sequence) || !r.frames || r.frames > frames_limit ||
        r.frames != left.size() || r.frames != right.size() || r.timing_changed > 1) return false;
    for (U32 i = 0; i < r.frames; ++i) {
        left[i] = clean(r.pcm.left[i]);
        right[i] = clean(r.pcm.right[i]);
    }
    return true;
}
} // namespace kj::vst3::isolation
