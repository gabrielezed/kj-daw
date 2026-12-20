#pragma once
#include <kj/session.hpp>

namespace kj {
// Derived media for the shared command layer (ADR-038): glue renders items with the audio module and
// admits the result as immutable float WAV content through the media module.
const MediaServices& application_media_services();
}
