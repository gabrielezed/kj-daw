#pragma once

#include <kj/project.hpp>

#include <filesystem>

namespace kj {

struct OfflineAudio {
    unsigned sample_rate;
    std::vector<std::int16_t> mono;
};

OfflineAudio render_reference(const Project& project, unsigned sample_rate = 48'000);
void save_wave(const std::filesystem::path& path, const OfflineAudio& audio);

} // namespace kj
