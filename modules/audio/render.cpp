#include <kj/render.hpp>

#include <kj/atomic_file.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace kj {
namespace {

constexpr unsigned max_seconds = 120;
constexpr std::uint64_t max_note_frames = 60'000'000;

struct Voice {
    std::uint64_t begin;
    std::uint64_t end;
    unsigned pitch;
    unsigned velocity;
};

void little(std::ostream& out, std::uint32_t value, unsigned bytes) {
    std::array<unsigned char, 4> encoded{};
    for (unsigned index = 0; index < bytes; ++index) {
        encoded[index] = static_cast<unsigned char>(value >> (index * 8));
    }
    out.write(reinterpret_cast<const char*>(encoded.data()), bytes);
}

} // namespace

OfflineAudio render_reference(const Project& project, unsigned sample_rate) {
    validate(project);
    const auto frame = [&](std::int64_t tick) { return frame_at({tick}, project.milli_bpm, sample_rate).value; };
    std::uint64_t frames = frame(0);
    std::uint64_t work = 0;
    std::vector<Voice> voices;
    for (const auto& track : project.tracks) {
        for (const auto& clip : track.clips) {
            frames = std::max(frames, frame(clip.start.value + clip.length.value));
            if (frames > static_cast<std::uint64_t>(sample_rate) * max_seconds) {
                throw Error(ErrorCode::limit, "Reference render exceeds 120 seconds");
            }
            for (const auto& note : clip.notes) {
                const auto& data = note.data;
                const auto start = clip.start.value + data.start.value;
                const auto begin = frame(start);
                const auto end = frame(start + data.duration.value);
                work += end - begin;
                if (work > max_note_frames) throw Error(ErrorCode::limit, "Reference render work exceeds budget");
                voices.push_back({begin, end, data.pitch, data.velocity});
            }
        }
    }

    std::vector<float> mix(static_cast<std::size_t>(frames), 0.0f);
    const auto fade = std::max(1u, sample_rate / 200);
    for (const auto& voice : voices) {
        const auto length = voice.end - voice.begin;
        const double frequency = 440.0 * std::exp2((static_cast<double>(voice.pitch) - 69) / 12);
        if (frequency >= sample_rate / 2.0) continue;
        const double angular = 2 * std::numbers::pi * frequency / sample_rate;
        const double level = 0.18 * voice.velocity / 127;
        for (std::uint64_t offset = 0; offset < length; ++offset) {
            const auto ramp = std::min<std::uint64_t>({offset, length - offset - 1, fade});
            const double envelope = static_cast<double>(ramp) / fade;
            mix[static_cast<std::size_t>(voice.begin + offset)] +=
                static_cast<float>(std::sin(angular * static_cast<double>(offset)) * level * envelope);
        }
    }
    OfflineAudio result{sample_rate, {}};
    result.mono.reserve(mix.size());
    for (const auto sample : mix) {
        result.mono.push_back(static_cast<std::int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767)));
    }
    return result;
}

void save_wave(const std::filesystem::path& path, const OfflineAudio& audio) {
    if (audio.sample_rate < 8'000 || audio.sample_rate > 192'000 ||
        audio.mono.size() > static_cast<std::size_t>(audio.sample_rate) * max_seconds) {
        throw Error(ErrorCode::limit, "Invalid wave size or sample rate");
    }
    AtomicFile file(path);
    auto& out = file.stream();
    const auto bytes = static_cast<std::uint32_t>(audio.mono.size() * 2);
    out.write("RIFF", 4);
    little(out, 36 + bytes, 4);
    out.write("WAVEfmt ", 8);
    little(out, 16, 4);
    little(out, 1, 2);
    little(out, 1, 2);
    little(out, audio.sample_rate, 4);
    little(out, audio.sample_rate * 2, 4);
    little(out, 2, 2);
    little(out, 16, 2);
    out.write("data", 4);
    little(out, bytes, 4);
    for (const auto sample : audio.mono) little(out, static_cast<std::uint16_t>(sample), 2);
    file.publish();
}

} // namespace kj
