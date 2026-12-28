#pragma once
#include <kj/sample_library.hpp>
#include <kj/session.hpp>

namespace kj {
// Derived media for the shared command layer (ADR-038): glue renders items with the audio module and
// admits the result as immutable float WAV content through the media module.
const MediaServices& application_media_services();
// ADR-115: the sample library of the user, one for the whole process. The first use reads only its list of folders.
SampleLibrary& application_sample_library();
}
