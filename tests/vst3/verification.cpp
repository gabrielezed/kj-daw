#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "library.hpp"
#include <kj/asset_media.hpp>
#include <kj/playback.hpp>
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/processor_domain.hpp>
#include <kj/wave_export.hpp>

#include "../../modules/audio/production_render.hpp"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <sstream>
#include <thread>
#include "fixture_editor.hpp"

juce::String verify_plugin_switch(const kj::DeviceCatalog&, const kj::DeviceState& instrument, bool strict);

namespace {
using namespace kj;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}


template<class Function>
void rejects(Function operation, ErrorCode expected, const char* message) {
    try { operation(); }
    catch (const Error& error) { require(error.code == expected, error.what()); return; }
    throw std::runtime_error(message);
}
}

int verify_vst3(const juce::File& bundle, juce::File directory) {
    directory = directory.getNonexistentChildFile("vst3-run", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    const auto path = [&](const char* name) {
        return std::filesystem::path(directory.getChildFile(name).getFullPathName().toWideCharPointer());
    };
    try {
        auto catalog = make_application_devices();
        const auto prior = DeviceCatalog(catalog);
        vst3::Host host(catalog);
        const auto scan = vst3::scan_isolated(bundle, {});
        require(scan.size() == 1, "Expected exactly one ABI fixture");
        report("Discovery " + juce::String(scan.front().type) + " / " + scan.front().description.version +
               " / SHA-256 " + juce::String(scan.front().fingerprint));
        const auto module = bundle.getChildFile("Contents/x86_64-win").getChildFile(bundle.getFileName());
        const auto fault = [&](const char* name) {
            const auto target = directory.getChildFile(juce::String(name) + ".vst3");
            require(module.copyFileTo(target), "Could not stage a scanner fault fixture");
            return target;
        };
        rejects([&] { vst3::scan_isolated(fault("kj-abi-crash"), {}); },
                ErrorCode::invalid, "Scanner crash did not fail");
        rejects([&] { vst3::scan_isolated(fault("kj-abi-malformed"), {}); },
                ErrorCode::format, "Malformed scanner response accepted");
        const auto hung = fault("kj-abi-timeout");
        rejects([&] { vst3::scan_isolated(hung, {}); }, ErrorCode::limit, "Scanner timeout did not fail");
        std::stop_source cancellation;
        std::jthread canceller([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            cancellation.request_stop();
        });
        rejects([&] { vst3::scan_isolated(hung, cancellation.get_token()); }, ErrorCode::conflict, "Scan cancellation failed");
        report("Scanner crash, malformed output, timeout and active cancellation passed.");
        for (const auto* name : {"kj-abi-mono", "kj-abi-huge"})
            rejects([&] { vst3::scan_isolated(fault(name), {}); }, ErrorCode::invalid, "Invalid module passed scanning");
        const auto excessive = vst3::scan_isolated(fault("kj-abi-many"), {});
        require(excessive.size() == 1, "Excessive inventory fixture missing");
        rejects([&] { host.admit(excessive.front()); }, ErrorCode::limit, "Excessive inventory admitted");
        report("Mono-only layout, oversized state and excessive parameter inventory rejected.");
        auto stale = scan.front();
        stale.fingerprint.front() = stale.fingerprint.front() == '0' ? '1' : '0';
        rejects([&] { host.admit(stale); }, ErrorCode::conflict, "Changed fingerprint admitted");
        require(!catalog.find(scan.front().type), "Discovery registered executable code");
        const auto type = host.admit(scan.front());
        require(!prior.find(type), "Older catalog snapshot gained a provider");
        const auto* provider = catalog.find(type);
        require(provider && provider->parameters.size() == device_max_descriptors && catalog.defaults(type).parameters.empty() && host.has_editor(provider), "Expected fixture descriptor and editor");
        report("Editable parameters " + juce::String(static_cast<int>(provider->parameters.size())) +
               ". Canonical preset bytes " + juce::String(static_cast<int>(catalog.defaults(type).opaque.size())));
        for (const auto setup : {ProcessorSetup{0, 256, 2, false}, ProcessorSetup{48000, 257, 2, true},
                                 ProcessorSetup{48000, 256, 1, false}})
            rejects([&] { provider->create_processor(catalog.defaults(type), setup); }, ErrorCode::invalid,
                    "Invalid processor configuration accepted");
        std::ostringstream discovery;
        write_instrument_types(discovery, catalog);
        report("Serialized instrument catalog bytes " + juce::String(static_cast<int>(discovery.str().size())));
        require(discovery.str().find(type) != std::string::npos, "Instrument absent from shared discovery");

        Session session(Project{"VST3 verification", 120'000, 1, {}}, catalog);
        const auto track = TrackId{session.commit(0, std::array<Command, 1>{AddTrack{"VST instrument"}}).created.front()};
        auto state = session.commit(1, std::array<Command, 1>{AssignInstrument{track, type}}).state;
        require(state.project->sources.empty(), "Editor test must start without MIDI content");
        {
            DeviceState saved;
            int commits = 0;
            bool refuse = true, incremental = false;
            auto editor = host.make_editor(state.project->tracks.front().instrument, [&](DeviceState next, auto edit) {
                incremental = edit.has_value();
                if (std::exchange(refuse, false)) throw Error(ErrorCode::conflict, "Injected revision conflict");
                saved = std::move(next);
                ++commits;
            }, [] {}, [](auto) {});
            juce::DocumentWindow window("Fixture native editor", juce::Colours::white, 0);
            window.setContentOwned(editor.first.release(), true);
            window.setVisible(true);
            auto& controls = editor.second;
            require(!controls.differs(), "Opening the editor generated a spurious checkpoint");
            require(kj::test::edit_fixture_level(window, 1) && controls.dirty(), "No slider notification");
            rejects(controls.checkpoint, ErrorCode::conflict, "Accepted unfinished gesture");
            require(kj::test::edit_fixture_level(window, 2), "Missing release");
            rejects(controls.checkpoint, ErrorCode::conflict, "Injected failure was swallowed");
            require(controls.dirty() && !commits, "Failed commit consumed pending state");
            controls.checkpoint();
            require(commits == 1 && !controls.differs(), "Gesture was not committed once");
            const auto peak = [&] {
                auto dsp = provider->create_processor(saved, {48'000, 256, 2, true});
                dsp->activate();
                std::array<float, 256> left{}, right{};
                const ProcessorEvent on{0, 60, 100, 1, true};
                dsp->process({0, {}, 120'000, 4, 4, false}, std::span(&on, 1), left, right);
                dsp->deactivate();
                return left.back();
            };
            require(std::abs(peak() - 0.75f) < 0.001f, "Slider did not reach restored processor");
            require(kj::test::edit_fixture_level(window, 3), "Preset action failed");
            controls.checkpoint();
            require(commits == 2 && std::abs(peak() - 0.2f) < 0.001f, "Preset or indirect parameter lost");
            require(kj::test::edit_fixture_level(window, 4) && controls.differs(), "Silent preset missed");
            controls.checkpoint();
            require(commits == 3 && std::abs(peak() - 0.1f) < 0.001f, "Silent preset lost");
            for (const auto action : {4, 3, 9, 8}) {
                controls.restore(catalog.defaults(type));
                require(kj::test::edit_fixture_level(window, 1) &&
                        kj::test::edit_fixture_level(window, action) &&
                        kj::test::edit_fixture_level(window, 2), "Structural gesture failed");
                const auto before = commits;
                controls.checkpoint();
                report("Fallback action " + juce::String(action));
                require(commits == before + 1 && !incremental, "Unsafe incremental checkpoint");
            }
            window.setVisible(false);
        }
        report("Original editor attached and released before MIDI content. Captured the actual new level from the attached fixture editor slider.");

        const auto level = std::ranges::find(provider->parameters, "Level", &ParameterDescriptor::label);
        require(level != provider->parameters.end(), "Level was absent from bounded parameter discovery");
        const std::string parameter(level->id);
        const auto clip = ClipId{session.commit(state.revision,
            std::array<Command, 1>{AddClip{track, "Phrase", {}, {1920}}}).created.front()};
        state = session.commit(state.revision + 1, std::array<Command, 1>{AddNote{clip, {{240}, {480}, 60, 100}}}).state;
        ProcessorDomain domain;
        const RenderConfig config{48'000, {}, true, &domain};
        const auto source = render_production_signal(*state.project, config, catalog).audio;
        const auto candidate = session.preview(state.revision,
            std::array<Command, 1>{SetDeviceParameter{track, parameter, 0.5}}).state;
        const auto edited = render_production_signal(*candidate.project, config, catalog).audio;
        require(source.channels() == 2 && source.frame_count() == 48'000, "Wrong production stereo extent");
        require(source.stereo[12'000 - 2] == 0 && std::abs(source.stereo[12'000] - 8192) < 3 &&
            std::abs(source.stereo[12'001] + 4096) < 3 && source.stereo[36'000] == 0, "Incorrect event timing or stereo levels");
        require(std::abs(edited.stereo[12'000] - 16384) < 3 &&
            session.snapshot().revision == state.revision, "Candidate failed to render independently");
        require(render_production_signal(*state.project, config, catalog).audio.stereo == source.stereo,
            "Candidate changed committed DSP");
        {
            auto shared = *state.project;
            auto native = shared.tracks.front();
            native.id = {shared.next_id++};
            native.instrument = catalog.defaults(catalog.default_type());
            native.clips.front().id = {shared.next_id++};
            shared.tracks.push_back(native);
            const auto direct = render_production_signal(shared, config, catalog).audio;
            require(direct.stereo != source.stereo, "Native lane did not contribute");
            const GroupId bus{shared.next_id++};
            shared.groups.push_back({bus, "Shared", 0, {{{shared.next_id++}, "kj.drive", -600}}});
            for (auto& lane : shared.tracks) lane.output = bus;
            const auto grouped = render_production_signal(shared, config, catalog).audio;
            require(grouped.stereo.size() == direct.stereo.size(), "Group changed extent");
            for (std::size_t i = 0; i < direct.stereo.size(); ++i)
                require(std::abs(grouped.stereo[i] - direct.stereo[i] * 0.50118723f) < 3,
                        "Shared native and VST3 group mismatch");
            report("Native and VST3 stereo group matched attenuated direct sum.");
        }
        auto captured = candidate.project->tracks.front().instrument;
        {
            ProcessorLease lease;
            const auto timing = lease.acquire(*provider, captured, {48'000, 256, 2, true}, &domain, {});
            std::array<float, 256> left{}, right{};
            lease.instance->process({0, {}, 120'000, 4, 4, false}, {}, left, right);
            captured = lease.instance->capture();
            captured.parameters.clear();
            require(timing.latency == 0 && timing.tail == 0, "Fixture latency or tail unexpected");
        }
        {
            const auto shown = provider->create_inspector(captured)->read();
            const auto& value = shown.at(static_cast<std::size_t>(level - provider->parameters.begin())).value;
            require(shown.size() == provider->parameters.size() && std::abs(std::get<double>(value) - 0.5) < 0.001,
                    "A value that only the preset holds was not read");
        }
        state = session.commit(state.revision, std::array<Command, 1>{CheckpointDeviceState{track, captured}}).state;
        const auto project_file = path("checkpoint.kj");
        ProjectStorage(project_file).save(*state.project);
        const auto reopened = load_project(project_file);
        require(reopened.tracks.front().instrument == captured && captured.opaque.size() > 240 * 1024,
            "Opaque state over previous capacity did not round-trip");
        require(render_production_signal(reopened, config, catalog).audio.stereo == edited.stereo,
            "Opaque preset alone did not restore the edited sound");
        require(session.undo(state.revision).project->tracks.front().instrument != captured &&
            session.redo(state.revision + 1).project->tracks.front().instrument == captured,
            "Checkpoint undo or redo lost device state");

        auto unavailable = make_application_devices();
        Session missing(reopened, unavailable);
        auto missing_view = missing.commit(0, std::array<Command, 1>{RenameTrack{track, "Unavailable"}}).state;
        ProjectStorage(path("unavailable.kj")).save(*missing_view.project);
        require(load_project(path("unavailable.kj")).tracks.front().instrument == captured, "Missing state was lost");
        rejects([&] { render_production_signal(reopened, config, unavailable); },
                ErrorCode::missing, "Production substituted output for a missing instrument");

        const auto discovered_again = vst3::scan_isolated(bundle, {});
        require(discovered_again.size() == 1 && discovered_again.front().type == type &&
            discovered_again.front().fingerprint == scan.front().fingerprint, "Discovery identity is unstable");
        rejects([&] { host.admit(discovered_again.front()); }, ErrorCode::conflict, "Active registration was replaced");

        ExportControl export_control;
        const auto destination = select_wave_destination(path("stereo.wav"));
        auto editor_during_job = host.make_editor(captured, [](auto, auto) {}, [] {}, [](auto) {});
        const auto result = export_wave(reopened, config, catalog, destination, false, export_control,
            [&](ExportProgress step) {
                if (step.stage != ExportStage::rendering || !editor_during_job.first) return;
                editor_during_job.first.reset();
                const auto refreshed = vst3::scan_isolated(bundle, {});
                require(refreshed.size() == 1 && refreshed.front().type == type, "Active export rescan failed");
            });
        require(!editor_during_job.first, "No active job teardown");
        require(result.frames == source.frame_count() && result.channels == 2, "Streamed VST3 export failed");
        save_wave(path("reference.wav"), edited);
        const auto read_wave = [&](const char* file) {
            std::ifstream input(path(file), std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(input), {});
        };
        require(read_wave("stereo.wav") == read_wave("reference.wav"), "Streamed PCM differs from admitted offline render");
        ExportControl cancelled;
        const auto cancelled_path = path("cancelled.wav");
        try {
            export_wave(reopened, config, catalog, select_wave_destination(cancelled_path), false, cancelled,
                [&](ExportProgress step) { if (step.stage == ExportStage::rendering) cancelled.cancel(); });
            throw std::runtime_error("Cancelled export completed");
        } catch (const AudioCancelled&) {}
        require(!std::filesystem::exists(cancelled_path), "Cancelled export published a destination");
        auto invalid = reopened;
        auto corrupt = std::vector<std::uint8_t>(captured.opaque.view().begin(), captured.opaque.view().end());
        corrupt.front() ^= 1;
        invalid.tracks.front().instrument.opaque = corrupt;
        rejects([&] { render_production_signal(invalid, config, catalog); }, ErrorCode::conflict,
                "Restored a different module fingerprint");
        corrupt.front() ^= 1;
        corrupt[64] = 'X';
        invalid.tracks.front().instrument.opaque = std::move(corrupt);
        rejects([&] { render_production_signal(invalid, config, catalog); }, ErrorCode::format,
                "Invalid opaque state reached a production render");

        std::vector<Command> repeats;
        for (std::int64_t i = 1; i < 132; ++i) repeats.emplace_back(DuplicateLinked{clip, track, {i * 1920}});
        const auto long_project = session.preview(state.revision + 2, repeats).state.project;
        ExportControl long_control;
        const auto long_wave = select_wave_destination(path("long-stereo.wav"));
        const auto long_result = export_wave(*long_project, config, catalog, long_wave, false, long_control);
        require(long_result.frames == 6'336'000 && long_result.channels == 2 &&
            std::filesystem::file_size(long_wave.path()) == 44 + 4 * long_result.frames,
            "Long VST3 WAV did not preserve the full stereo arrangement");
        report(verify_plugin_switch(catalog, catalog.defaults(type), true).trimEnd());
        report("Long stereo export 132 seconds / 6336000 frames. Malformed opaque preset rejected.");
        report("Stereo 48 kHz, maximum block 256, latency and tail zero. Candidate, checkpoint, persistence, undo/redo, unavailable preservation, rescan, and streamed WAV PASS.");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}

int verify_external_vst3(const juce::File& bundle, juce::File directory) {
    directory = directory.getNonexistentChildFile("vst3-external", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        auto catalog = make_application_devices();
        vst3::Host host(catalog);
        const auto scan = vst3::scan_isolated(bundle, {});
        require(scan.size() == 1, "The selected VST3 must expose one supported instrument class");
        const auto& entry = scan.front();
        report(entry.description.name + " " + entry.description.version + " / " + entry.description.manufacturerName);
        report("Class " + juce::String(entry.type) + " / SHA-256 " + juce::String(entry.fingerprint));
        report("Discovered input channels " + juce::String(entry.description.numInputChannels) +
            " and output channels " + juce::String(entry.description.numOutputChannels));
        const auto type = host.admit(entry);
        const auto* provider = catalog.find(type);
        const auto initial = catalog.defaults(type);
        report("Admitted " + juce::String(static_cast<int>(provider->parameters.size())) +
               " parameters and " + juce::String(static_cast<int>(initial.opaque.size())) + " canonical preset bytes.");
        require(host.has_editor(provider), "The original editor is unavailable");
        for (int i = 0; i < 2; ++i) {
            auto editor = host.make_editor(initial, [](auto, auto) {}, [] {}, [](auto) {});
            juce::DocumentWindow window("Independent VST3 editor", juce::Colours::white, 0);
            window.setContentOwned(editor.first.release(), true);
            window.setVisible(true);
            require(editor.first == nullptr, "Editor ownership was not transferred");
            window.setVisible(false);
        }
        report("Original editor attached twice and released.");
        ProcessorDomain domain;
        {
            ProcessorLease lease;
            const auto timing = lease.acquire(*provider, initial, {48'000, 256, 2, true}, &domain, {});
            report("48000 Hz / 256 samples / stereo / latency " + juce::String(timing.latency) +
                " / tail frames " + juce::String(timing.tail));
        }
        Session session(Project{"Independent VST3", 120'000, 1, {}}, catalog);
        const auto track = TrackId{session.commit(0, std::array<Command, 1>{AddTrack{"Instrument"}}).created.front()};
        session.commit(1, std::array<Command, 1>{AssignInstrument{track, type}});
        const auto clip = ClipId{session.commit(2, std::array<Command, 1>{AddClip{track, "Phrase", {}, {1920}}}).created.front()};
        const auto state = session.commit(3, std::array<Command, 1>{AddNote{clip, {{200}, {960}, 60, 100}}}).state;
        const auto path = std::filesystem::path(directory.getChildFile("independent.kj").getFullPathName().toWideCharPointer());
        ProjectStorage(path).save(*state.project);
        const auto project = load_project(path);
        require(project.tracks.front().instrument == initial, "Independent plugin state did not round-trip");
        const RenderConfig config{48'000, {}, true, &domain};
        const auto signal = render_production_signal(project, config, catalog).audio;
        int left = 0, right = 0;
        for (std::size_t i = 0; i < signal.stereo.size(); i += 2) {
            left = std::max(left, std::abs(int(signal.stereo[i])));
            right = std::max(right, std::abs(int(signal.stereo[i + 1])));
        }
        require(left > 0 && right > 0, "The reopened project did not render stereo plugin audio");
        report("Reopened production render " + juce::String(signal.frame_count()) + " frames, peaks " +
            juce::String(left) + " and " + juce::String(right) + " on the signed PCM16 scale.");
        ExportControl control;
        const auto destination = select_wave_destination(path.parent_path() / "independent.wav", path);
        const auto exported = export_wave(project, config, catalog, destination, false, control);
        require(exported.frames == signal.frame_count() && exported.channels == 2, "Independent streaming export failed");
        report(verify_plugin_switch(catalog, initial, false).trimEnd()); // Not every plug-in sustains a note.
        report("PASS controlled load, editor attachment, canonical project reopen and streamed production stereo WAV.");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}

namespace {
vst3::ScanEntry cached_effect(const juce::File& bundle, const juce::File& directory) {
    {
        vst3::Library cold({}, {}, directory, {bundle});
        cold.refresh(false);
        require(cold.finish() == 1, "Expected one cold scan");
        require(!cold.offers().empty(), "No effect discovered");
    }
    vst3::Library warm({}, {}, directory, {bundle});
    warm.refresh(false);
    require(warm.finish() == 0, "Restart did not reuse the scan");
    const auto offers = warm.offers();
    require(offers.size() == 1 && !offers.front().description.isInstrument, "Expected one effect");
    return offers.front();
}
}

// Insert effects: discovery, admission as an effect, chain state, persistence and audible processing.
int verify_vst3_effect(const juce::File& bundle, juce::File directory) {
    directory = directory.getNonexistentChildFile("vst3-effect-run", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        auto catalog = make_application_devices();
        vst3::Host host(catalog);
        const auto type = host.admit(cached_effect(bundle, directory));
        const auto* provider = catalog.processor_effect(type);
        require(provider && !catalog.find(type), "The effect was not admitted as an insert effect");
        require(host.has_editor(provider), "The effect editor is unavailable");
        report("Admitted effect " + juce::String(type) + " with " +
               juce::String(static_cast<int>(provider->parameters.size())) + " parameters.");
        const auto gain = std::ranges::find(provider->parameters, "Gain", &ParameterDescriptor::label);
        require(gain != provider->parameters.end(), "Gain parameter missing from discovery");

        Session session(Project{"Effect chain", 120'000, 1, {}}, catalog);
        auto state = session.commit(0, std::array<Command, 1>{AddTrack{"Synth"}}).state;
        const auto track = state.project->tracks.front().id;
        const auto clip = ClipId{session.commit(state.revision, std::array<Command, 1>{AddClip{track, "Phrase", {}, {1920}}}).created.front()};
        state = session.commit(state.revision + 1, std::array<Command, 1>{AddNote{clip, {{0}, {960}, 60, 100}}}).state;
        state = session.commit(state.revision, std::array<Command, 1>{AddInsert{track.value, type, 0}}).state;
        const auto slot = state.project->tracks.front().inserts.front();
        require(slot.state.type == type && !slot.state.opaque.empty(), "Insert did not capture the plug-in state");

        ProcessorDomain domain;
        const RenderConfig config{48'000, {}, true, &domain};
        const auto peak = [&](const Project& project) {
            const auto signal = render_production_signal(project, config, catalog).audio;
            int level = 0;
            for (const auto sample : signal.stereo) level = std::max(level, std::abs(int(sample)));
            return level;
        };
        const auto bypassed = session.preview(state.revision, std::array<Command, 1>{BypassInsert{track.value, slot.id, true}}).state;
        const auto dry = peak(*bypassed.project);
        const auto half = peak(*state.project);
        require(dry > 1000 && std::abs(half * 2 - dry) <= 4, "The effect did not apply its default gain");
        std::istringstream edit("KJ-EDIT 1\ninserts.set-parameter " + std::to_string(track.value) + ' ' +
                                std::to_string(slot.id.value) + " \"" + std::string(gain->id) + "\" \"f:0.25\"\n");
        state = session.commit(state.revision, read_batch(edit)).state;
        const auto quarter = peak(*state.project);
        require(std::abs(quarter * 4 - dry) <= 8, "The edited gain parameter did not reach processing");
        report("Dry peak " + juce::String(dry) + ", default gain " + juce::String(half) + ", edited gain " + juce::String(quarter) + ".");

        // ADR-078: the plug-in's own words for its values, from an isolated child.
        {
            const auto index = static_cast<std::size_t>(gain - provider->parameters.begin());
            const auto device = find_device(*state.project, catalog, track.value, slot.id.value);
            require(static_cast<bool>(provider->create_inspector), "The effect cannot be inspected");
            const auto inspector = provider->create_inspector(device.effective);
            const auto shown = inspector->read().at(index);
            require(std::abs(std::get<double>(shown.value) - 0.25) < 1e-6 && shown.text == "25.0" && shown.default_text == "50.0" && shown.unit == "%",
                    "The inspected gain is wrong");
            const auto found = inspector->match(index, "75 %");
            require(std::abs(std::get<double>(found.value) - 0.75) < 0.001 && found.text == "75.0", "The text did not find its value");
            rejects([&] { inspector->match(index, "200 %"); }, ErrorCode::invalid, "Accepted a text outside the range");
            rejects([&] { inspector->match(index, "3 dB"); }, ErrorCode::invalid, "Accepted another unit");
            require(inspector->read().at(index).text == "25.0", "A refused text ended the inspector");
            const auto preset = provider->create_inspector(slot.state)->read().at(index);
            require(preset.text == "50.0", "The preset value is wrong");
            report("Inspected values and texts passed.");
        }
        // ADR-079: a preset from another version of the plug-in is adopted. A project state is not.
        {
            const auto original = slot.state.opaque.view();
            std::vector<std::uint8_t> bytes(original.begin(), original.end());
            bytes.front() = bytes.front() == '0' ? '1' : '0';
            auto other = slot.state;
            other.opaque = bytes;
            rejects([&] { provider->validate(other); }, ErrorCode::conflict, "Accepted a project state of another binary");
            require(provider->adopt(other) == slot.state, "Did not adopt a preset of another binary");
            bytes.resize(100);
            other.opaque = bytes;
            bool refused{};
            try { provider->adopt(other); } catch (const Error&) { refused = true; }
            require(refused, "Adopted a truncated preset");
        }
        // ADR-080: a preset file carries the explicit values, and comes back through the plug-in itself.
        {
            const auto& files = *provider->preset_files;
            const auto device = find_device(*state.project, catalog, track.value, slot.id.value);
            const auto file = files.write(device.effective);
            const auto back = files.read(file);
            require(back.parameters.empty() && back.opaque != slot.state.opaque, "The file does not hold the edited values");
            const auto index = static_cast<std::size_t>(gain - provider->parameters.begin());
            require(provider->create_inspector(back)->read().at(index).text == "25.0", "The file lost the explicit gain");
            const auto original = slot.state.opaque.view().subspan(64);
            require(std::ranges::equal(files.write(slot.state), original), "A state without explicit values was rewritten");
            auto wrong = file;
            wrong[8] = wrong[8] == 'A' ? 'B' : 'A';
            rejects([&] { files.check(wrong); }, ErrorCode::format, "Accepted the header of another plug-in");
            rejects([&] { files.read(wrong); }, ErrorCode::format, "Accepted a preset file of another plug-in");
            wrong = file;
            wrong.resize(wrong.size() - 8);
            rejects([&] { files.read(wrong); }, ErrorCode::format, "Accepted a truncated preset file");
            report("Preset files passed.");
        }

        const auto path = std::filesystem::path(directory.getChildFile("effect.kj").getFullPathName().toWideCharPointer());
        ProjectStorage(path).save(*state.project);
        const auto reopened = load_project(path);
        require(reopened.tracks.front().inserts == state.project->tracks.front().inserts, "Insert state did not round-trip");
        require(peak(reopened) == quarter, "The reopened project rendered a different effect result");

        bool committed = false;
        auto editor = host.make_editor(slot.state, [&](DeviceState, auto) { committed = true; }, [] {}, [](auto) {});
        juce::DocumentWindow window("VST3 effect editor", juce::Colours::white, 0);
        window.setContentOwned(editor.first.release(), true);
        window.setVisible(true);
        // Live input fed to the open editor runs through its own instance without creating an edit.
        require(static_cast<bool>(editor.second.monitor), "The effect editor cannot follow live input");
        std::vector<float> live_left(1000, 0.25f), live_right(1000, -0.25f);
        editor.second.monitor(live_left, live_right, 44'100);
        editor.second.monitor(live_left, live_right, 48'000);
        for (int i = 0; i < 6; ++i) editor.second.service([](std::string_view, ParameterValue) { return false; });
        require(!committed && !editor.second.dirty() && !editor.second.differs(), "Monitoring live input changed the effect state");
        window.setVisible(false);
        report("PASS effect discovery, admission, chain parameters, persistence, render, editor attachment and live monitoring.");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}

// #128: several folders, each searched, reported and stored on its own.
int verify_vst3_folders(const juce::File& instrument, const juce::File& effect, juce::File directory) {
    directory = directory.getNonexistentChildFile("vst3-folders-run", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        using State = vst3::SearchedFolder::State;
        const auto settings = directory.getChildFile("settings"), standard = directory.getChildFile("Standard"),
                   first = directory.getChildFile("First"), second = directory.getChildFile("Second"),
                   away = directory.getChildFile("Away"), cache = settings.getChildFile("vst3-library-v2.xml"),
                   list = settings.getChildFile("plugin-folders.xml");
        require(instrument.copyDirectoryTo(first.getChildFile("Vendor").getChildFile(instrument.getFileName())) &&
                effect.copyDirectoryTo(second.getChildFile(effect.getFileName())) && settings.createDirectory().wasOk(),
                "Cannot copy the fixtures");
        const auto open = [&](bool full = false) {
            auto library = std::make_unique<vst3::Library>(nullptr, nullptr, settings, juce::Array<juce::File>{standard});
            library->refresh(full);
            return library;
        };
        const auto refused = [](const auto& edit) {
            try { edit(); } catch (const Error&) { return true; }
            return false;
        };
        const auto instruments = [](const vst3::Library& library) {
            return std::ranges::count_if(library.offers(), [](const auto& entry) { return entry.description.isInstrument; });
        };

        // The folder of an earlier version is in the scan cache and moves to its own file.
        juce::XmlElement old("kj-vst3-library");
        old.createNewChildElement("folder")->setAttribute("path", first.getFullPathName());
        require(cache.replaceWithText(old.toString(juce::XmlElement::TextFormat().withoutHeader())), "Cannot write the old cache");
        {
            auto library = open();
            require(library->finish() == 1 && library->offers().size() == 1 && instruments(*library) == 1,
                    "The folder of an earlier version was lost");
            library->add_folder(second);
            require(library->finish() == 1, "Adding a folder scanned an unchanged module again");
            const auto folders = library->folders();
            require(library->offers().size() == 2 && folders.size() == 3 && folders[0].standard &&
                    folders[0].state == State::missing && folders[1].state == State::found && folders[1].plugins == 1 &&
                    folders[2].state == State::found && folders[2].plugins == 1, "The two folders were not both searched");
            require(refused([&] { library->add_folder(second); }) && refused([&] { library->add_folder(away); }) &&
                    refused([&] { library->remove_folder(standard.getFullPathName()); }) &&
                    refused([&] { library->change_folder(first.getFullPathName(), second); }) && library->folders().size() == 3,
                    "A folder that is listed, missing or standard was accepted");
        }
        // A lost or damaged cache costs a new scan and no folder.
        require(cache.replaceWithText("<kj-vst3-library"), "Cannot damage the cache");
        {
            auto library = open();
            require(library->finish() == 2 && library->offers().size() == 2, "The folders were lost with the cache");
        }
        report("Migration, two folders, refused edits and a damaged cache passed.");

        // A missing folder is named, does not stop the other one and needs no new scan when it returns.
        require(first.moveFileTo(away), "Cannot move the folder away");
        {
            auto library = open();
            require(library->finish() == 0 && library->offers().size() == 1 && instruments(*library) == 0 &&
                    library->folders()[1].state == State::missing && library->report().contains(first.getFullPathName()),
                    "A missing folder was not reported or stopped the other one");
        }
        require(away.moveFileTo(first), "Cannot bring the folder back");
        {
            auto library = open();
            require(library->finish() == 0 && library->offers().size() == 2, "A returning folder was scanned again");
        }
        // So is a folder beyond a limit.
        auto deep = first;
        for (int i = 0; i <= 17; ++i) deep = deep.getChildFile("d");
        require(deep.createDirectory().wasOk(), "Cannot create a deep folder");
        {
            auto library = open();
            library->finish();
            require(library->folders()[1].state == State::incomplete && library->folders()[1].problem.isNotEmpty() &&
                    library->folders()[2].state == State::found && library->offers().size() == 2,
                    "A folder over a limit was not reported or stopped the search");
        }
        report("Missing, returning and oversized folders passed.");

        {
            // Edits during a search are kept and searched after it.
            auto library = open(true);
            library->change_folder(second.getFullPathName(), first.getChildFile("Vendor"));
            library->remove_folder(first.getFullPathName());
            library->finish();
            require(library->offers().size() == 1 && instruments(*library) == 1 && library->folders().size() == 2,
                    "Edits during a search were lost");
            library->remove_folder(first.getChildFile("Vendor").getFullPathName());
            require(library->finish() == 0 && library->offers().empty(), "Removing a folder kept its plug-ins");
            require(first.getChildFile("Vendor").getChildFile(instrument.getFileName()).exists() &&
                    second.getChildFile(effect.getFileName()).exists(), "Removing a folder touched its files");
        }
        {
            auto library = open();
            library->finish();
            require(library->folders().size() == 1, "A removed folder came back after a restart");
            library->add_folder(second);
            library->finish();
        }
        require(list.replaceWithText("<kj-plugin-folders"), "Cannot damage the folder list");
        {
            auto library = open();
            library->finish();
            require(library->folders().size() == 1 && library->report().contains("damaged") &&
                    settings.getChildFile("plugin-folders.damaged.xml").existsAsFile(), "A damaged folder list was not reported");
        }
        report("PASS plug-in folders: migration, add, change, remove, restart, missing, oversized and damaged lists.");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}

// Opt-in local probe. Never package vendor binaries or generated project state.
int verify_external_effect(const juce::File& bundle, juce::File directory) {
    directory = directory.getNonexistentChildFile("external-effect", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        const auto root = std::filesystem::path(directory.getFullPathName().toWideCharPointer());
        auto catalog = make_application_devices();
        vst3::Host host(catalog);
        const auto type = host.admit(cached_effect(bundle, directory));
        report("Cold scan, cached restart and admission passed");
        OfflineAudio hit{48000, {}, {}, true};
        hit.stereo.resize(96000);
        for (int i = 0; i < 4800; ++i) {
            const auto v = static_cast<std::int16_t>(16000 * std::sin(i * 0.06) * std::exp(-i / 1200.0));
            hit.stereo[2*i] = v;
            hit.stereo[2*i+1] = v / 2;
        }
        save_wave(root / "hit.wav", hit);
        Session session(Project{"Effect probe", 120000, 1, {}}, catalog);
        const Command setup[]{AdmitAudioAsset{"Hit", AssetMedia::import(root / "hit.wav")}, AddTrack{"Audio"}};
        const auto initial = session.commit(0, setup).state;
        const auto track = initial.project->tracks.front().id;
        const Command edits[]{SetTrackAudio{track, {1}, {}}, AddInsert{track.value, type, 0}};
        const auto wet = session.commit(initial.revision, edits).state;
        const auto id = wet.project->tracks.front().inserts.front().id;
        const Command bypass[]{BypassInsert{track.value, id, true}};
        const auto dry = session.preview(wet.revision, bypass).state;
        ProcessorDomain domain;
        const RenderConfig config{48000, {}, true, &domain};
        const auto reference = render_production_signal(*dry.project, config, catalog).audio;
        const auto signal = render_production_signal(*wet.project, config, catalog).audio;
        save_wave(root / "dry.wav", reference);
        save_wave(root / "wet.wav", signal);
        auto plan = prepare_playback(*wet.project, 48000, catalog, {}, false, &domain);
        auto mix = prepare_mix(*wet.project, plan, true);
        auto scratch = std::make_unique<MixScratch>();
        auto tap = std::make_unique<EffectTap>();
        tap->slot.store(id.value);
        std::array<float, playback_block> l{}, r{}, a{}, b{};
        float input{}, output{}, difference{}, tail{};
        for (std::uint64_t t = 0; t < plan.frames;) {
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(playback_block, plan.frames - t));
            mix_stereo(plan, mix, t, std::span(l).first(n), std::span(r).first(n), *scratch, {}, {}, tap.get());
            require(tap->read(a, b) == n, "Missing input tap");
            for (std::size_t i = 0; i < n; ++i) {
                input = std::max(input, std::abs(a[i]));
                output = std::max(output, std::abs(l[i]));
                difference = std::max(difference, std::abs(l[i] - a[i]));
                if (t + i >= 4800) tail = std::max(tail, std::abs(l[i]));
            }
            t += n;
        }
        report("Live graph left input/output/delta/tail peaks " + juce::String(input, 7) + " / " +
               juce::String(output, 7) + " / " + juce::String(difference, 7) + " / " + juce::String(tail, 7));
        ExportControl control;
        const auto destination = select_wave_destination(root / "export.wav", root / "probe.kj");
        const auto result = export_wave(*wet.project, config, catalog, destination, false, control);
        require(result.frames == signal.frame_count() && result.channels == 2, "Wrong stereo export extent");
        report("Stereo WAV frames " + juce::String(static_cast<juce::int64>(result.frames)));
        require(input > 0 && output > 0 && difference > 0, "No measurable effect");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}

// MIX-002 Pro-R 2 investigation. Renders one effect over the same stereo hit with fresh instances,
// then with other block partitions, and reports where and how much the PCM16 output differs.
// Fresh instances that already differ at one block size point at state inside the plug-in
// (randomized modulation, threads); equal instances that differ only across partitions point at
// block-size dependent processing. Results go to result.txt in the output directory.
int verify_effect_determinism(const juce::File& bundle, juce::File directory) {
    directory = directory.getNonexistentChildFile("effect-determinism", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) {
        directory.getChildFile("result.txt").appendText(line + "\n");
        std::cout << line << '\n';
    };
    try {
        const auto root = std::filesystem::path(directory.getFullPathName().toWideCharPointer());
        auto catalog = make_application_devices();
        vst3::Host host(catalog);
        const auto type = host.admit(cached_effect(bundle, directory));
        OfflineAudio hit{48000, {}, {}, true};
        hit.stereo.resize(96000);
        for (int i = 0; i < 4800; ++i) {
            const auto v = static_cast<std::int16_t>(16000 * std::sin(i * 0.06) * std::exp(-i / 1200.0));
            hit.stereo[2 * static_cast<std::size_t>(i)] = v;
            hit.stereo[2 * static_cast<std::size_t>(i) + 1] = static_cast<std::int16_t>(v / 2);
        }
        save_wave(root / "hit.wav", hit);
        Session session(Project{"Determinism probe", 120000, 1, {}}, catalog);
        const Command setup[]{AdmitAudioAsset{"Hit", AssetMedia::import(root / "hit.wav")}, AddTrack{"Audio"}};
        const auto initial = session.commit(0, setup).state;
        const auto track = initial.project->tracks.front().id;
        const Command edits[]{SetTrackAudio{track, {1}, {}}, AddInsert{track.value, type, 0}};
        const auto wet = session.commit(initial.revision, edits).state;
        ProcessorDomain domain;
        const RenderConfig config{48000, {}, true, &domain};
        const auto render = [&](std::size_t block) {
            const auto prepared = prepare_production_render(*wet.project, config, catalog, true, {});
            std::vector<std::int16_t> pcm;
            process_production_render(prepared, block, {}, [&](std::span<const std::int16_t> part) {
                pcm.insert(pcm.end(), part.begin(), part.end());
            });
            return pcm;
        };
        const auto compare = [&](const juce::String& label, const std::vector<std::int16_t>& a,
                                 const std::vector<std::int16_t>& b) {
            require(a.size() == b.size(), "Render lengths differ");
            int peak = 0;
            std::int64_t first = -1;
            std::size_t count = 0;
            for (std::size_t i = 0; i < a.size(); ++i) {
                const auto d = std::abs(int(a[i]) - int(b[i]));
                if (d == 0) continue;
                if (first < 0) first = static_cast<std::int64_t>(i / 2);
                peak = std::max(peak, d);
                ++count;
            }
            report(label + ": max PCM16 difference " + juce::String(peak) + ", differing samples " +
                   juce::String(static_cast<juce::int64>(count)) + ", first differing frame " +
                   juce::String(static_cast<juce::int64>(first)));
            return peak;
        };
        const auto reference = render(playback_block);
        report("Frames " + juce::String(static_cast<juce::int64>(reference.size() / 2)) + " at 48 kHz, effect " +
               juce::String(type));
        int instances = 0, partitions = 0;
        for (int run = 2; run <= 4; ++run)
            instances = std::max(instances, compare("Fresh instance " + juce::String(run) + " vs 1 at 256", reference,
                                                    render(playback_block)));
        for (const std::size_t block : {std::size_t{64}, std::size_t{97}, std::size_t{128}})
            partitions = std::max(partitions, compare("Fresh instance at block " + juce::String(static_cast<int>(block)) +
                                                      " vs 256", reference, render(block)));
        report(instances ? "RESULT fresh instances differ at a fixed block size: state inside the plug-in" :
               partitions ? "RESULT fresh instances match, block partitions differ: block-size dependent processing" :
                            "RESULT deterministic for fresh instances and block partitions");
        // Exit code 2 records a nondeterministic plug-in without treating the probe as broken.
        return instances || partitions ? 2 : 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}
