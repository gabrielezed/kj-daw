#include <kj/media_services.hpp>

#include <kj/asset_media.hpp>
#include <kj/playback.hpp>

namespace kj {
const MediaServices& application_media_services() {
    static const MediaServices services{
        [](const Project& project, std::span<const AudioRegion> regions) {
            const auto glued = glue_regions(project, regions);
            return DerivedAudio{glued.start, AssetMedia::create(glued.rate, glued.channels, glued.samples)};
        },
        [](const Project& project, const PlacedPair& pair) { return measure_pair(project, pair); },
    };
    return services;
}
}
