#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <sstream>

int main() {
    using namespace kj;
    Project project{"Provider-free", 120'000, 4,
        {{{1}, "Unknown", {{{2}, "Clip", {}, {960}, {1}}}, {"absent.device", 77, {{"mix", 0.5}}, {0, 0xff, 8}}}},
        {{{1}, "Notes", {960}, {{{3}, {{}, {960}, 69, 100}}}}}, 2};
    const DeviceCatalog no_providers;
    Session session(project, no_providers);
    std::istringstream edit("KJ-EDIT 1\ntracks.set-gain 1 -500\n");
    const auto saved = session.commit(0, read_batch(edit));
    std::stringstream wire;
    write_project(wire, *saved.state.project);
    if (read_project(wire) != *saved.state.project) return 1;
    const auto plan = prepare_playback(*saved.state.project, 48'000, no_providers);
    if (plan.frames != 24'000 || plan.unavailable != std::vector<TrackId>{{1}} || !plan.voices.empty()) return 2;
    try { (void)render_production_signal(project, {}, no_providers); }
    catch (const Error& error) { return error.code == ErrorCode::missing ? 0 : 3; }
    return 4;
}
