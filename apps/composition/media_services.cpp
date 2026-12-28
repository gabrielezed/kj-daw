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
        [](std::string_view sound) {
            auto loaded = application_sample_library().load(sound);
            return LibraryAudio{std::move(loaded.name), std::move(loaded.content)};
        },
    };
    return services;
}

SampleLibrary& application_sample_library() {
    static SampleLibrary library(default_sample_folder(), default_library_data_folder());
    return library;
}
}
