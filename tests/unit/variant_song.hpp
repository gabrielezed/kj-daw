#pragma once

// A session that is edited, read and rendered like a client does it, for the tests of variants.
#include "project_fixture.hpp"

#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_diff.hpp>
#include <kj/queries.hpp>
#include <kj/render.hpp>

#include <cmath>
#include <memory>
#include <random>
#include <span>

namespace kj::test {

// A mono tone that never repeats a sample, so that any shift or gap shows.
inline std::shared_ptr<const AudioAssetContent> sweep(std::uint32_t rate, std::uint32_t frames) {
    std::string bytes;
    const auto put = [&](std::uint32_t value, int size) { while (size--) { bytes += static_cast<char>(value & 255); value >>= 8; } };
    bytes += "RIFF"; put(36 + frames * 2, 4);
    bytes += "WAVEfmt "; put(16, 4); put(1, 2); put(1, 2); put(rate, 4); put(rate * 2, 4); put(2, 2); put(16, 2);
    bytes += "data"; put(frames * 2, 4);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const auto at = static_cast<double>(i) / rate;
        put(static_cast<std::uint16_t>(static_cast<std::int16_t>(9000 * std::sin(at * (400 + 300 * at)))), 2);
    }
    const auto path = std::filesystem::current_path() / ("sweep-" + std::to_string(std::random_device{}()) + ".wav");
    std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return content;
}

struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices, application_media_services()};

    const Project& project() const { return *session.snapshot().project; }
    EditResult run(const std::string& lines) {
        INFO(lines);
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        return session.commit(session.snapshot().revision, read_batch(input));
    }
    std::string add(const std::string& line) { return std::to_string(run(line).created.front()); }
    std::string read(std::string_view kind, const ValueMap& fields = {}) const {
        std::ostringstream out;
        write_client_json(out, read_project(kind, project(), devices, fields));
        return out.str();
    }
    // Six seconds at 48 kHz, both sides.
    std::vector<float> render() const {
        const auto plan = prepare_playback(project(), 48'000, devices);
        const auto mix = prepare_mix(project(), plan, true);
        auto scratch = std::make_unique<MixScratch>();
        constexpr std::size_t block = 256, frames = 1125 * block;
        std::vector<float> sound(2 * frames);
        const std::span left(sound.data(), frames), right(sound.data() + frames, frames);
        for (std::size_t at = 0; at < frames; at += block)
            REQUIRE(mix_stereo(plan, mix, at, left.subspan(at, block), right.subspan(at, block), *scratch));
        return sound;
    }
};

inline std::string saved(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}
inline Project loaded(const std::string& text) {
    std::istringstream in(text);
    return read_project(in);
}

} // namespace kj::test
