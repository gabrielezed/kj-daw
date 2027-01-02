#include "fixture_common.hpp"

namespace {
const char* const features[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER,
                                CLAP_PLUGIN_FEATURE_STEREO, nullptr};
const clap_plugin_descriptor_t descriptor = {
    CLAP_VERSION_INIT,
    "kj.test.clap-instrument",
    "KJ CLAP Instrument",
    "KJ Tests",
    "https://github.com/gabrielezed/kj-daw",
    nullptr,
    nullptr,
    "1.0.0",
    "KJ CLAP instrument fixture",
    features,
};
bool CLAP_ABI entry_init(const char* path) {
    return kj::clap_fixture::entry_init(&descriptor, true, path);
}
void CLAP_ABI entry_deinit() { kj::clap_fixture::entry_deinit(); }
const void* CLAP_ABI entry_factory(const char* id) { return kj::clap_fixture::entry_get_factory(id); }
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, entry_init, entry_deinit,
                                                               entry_factory};
