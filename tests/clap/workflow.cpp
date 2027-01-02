#include "test_support.hpp"
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/preset_library.hpp>
#include <kj/processor_domain.hpp>
#include <kj/render.hpp>
#include <kj/wave_export.hpp>
#include "../../modules/audio/production_render.hpp"
#include "transport/DeviceHosting.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
using namespace kj::clap_test;

std::shared_ptr<const AudioAssetContent> constant_stereo(unsigned frames, float left, float right) {
    std::vector<float> samples(static_cast<std::size_t>(frames) * 2, 0.f);
    for (unsigned i = 0; i < frames; ++i) {
        samples[2 * i] = left;
        samples[2 * i + 1] = right;
    }
    return AssetMedia::create(48'000, 2, samples);
}

std::shared_ptr<const AudioAssetContent> impulse_stereo(unsigned frames, unsigned at, float left, float right) {
    std::vector<float> samples(static_cast<std::size_t>(frames) * 2, 0.f);
    if (at < frames) {
        samples[2 * at] = left;
        samples[2 * at + 1] = right;
    }
    return AssetMedia::create(48'000, 2, samples);
}

ReferenceSignal render_signal(const Project& project, const DeviceCatalog& devices, ProcessorDomain& domain) {
    return render_production_signal(project, RenderConfig{48'000, {}, true, &domain}, devices);
}

int peak16(const ReferenceSignal& signal) {
    int result = 0;
    for (const auto sample : signal.audio.stereo) result = std::max(result, std::abs(static_cast<int>(sample)));
    return result;
}

std::vector<std::int16_t> render_blocks(const Project& project, const DeviceCatalog& devices, std::size_t block) {
    ProcessorDomain domain;
    const RenderConfig config{48'000, {}, true, &domain};
    const auto prepared = prepare_production_render(project, config, devices, true, {});
    std::vector<std::int16_t> pcm;
    process_production_render(prepared, block, {}, [&](std::span<const std::int16_t> part) {
        pcm.insert(pcm.end(), part.begin(), part.end());
    });
    return pcm;
}
} // namespace

int verify_clap_workflow(const juce::File& instrument, const juce::File& effect, juce::File directory) {
    directory = directory.getNonexistentChildFile("clap-workflow-run", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        const auto instrumentScan = clap::scan_isolated(instrument, {});
        const auto effectScan = clap::scan_isolated(effect, {});
        require(instrumentScan.size() == 1 && instrumentScan.front().instrument, "Expected one CLAP instrument");
        require(effectScan.size() == 1 && !effectScan.front().instrument, "Expected one CLAP effect");

        const auto presetsFolder = directory.getChildFile("presets");
        require(presetsFolder.createDirectory().wasOk(), "Cannot create the CLAP preset folder");
        auto catalog = make_application_devices();
        const auto presets = std::make_shared<PresetLibrary>(
            std::filesystem::path(presetsFolder.getFullPathName().toWideCharPointer()));
        catalog.use_presets(presets);
        clap::Host host(catalog);
        const auto instrumentType = host.admit(instrumentScan.front());
        const auto effectType = host.admit(effectScan.front());
        const auto* instrumentProvider = catalog.find(instrumentType);
        const auto* effectProvider = catalog.processor_effect(effectType);
        require(instrumentProvider && effectProvider, "CLAP fixtures were not admitted");
        require(instrumentProvider->format == "CLAP" && effectProvider->format == "CLAP",
                "CLAP providers do not expose their format metadata");
        require(instrumentProvider->timed_parameters && effectProvider->timed_parameters,
                "CLAP providers do not opt in to timed automation points");
        require(instrumentProvider->isolated_processing && effectProvider->isolated_processing,
                "CLAP providers are not isolated");

        // Exact notes, MIDI controls, transport, tempo, meter and reset.
        {
            auto processor = instrumentProvider->create_processor(catalog.defaults(instrumentType),
                                                                  {48'000, 256, 2, true});
            const auto timing = processor->activate();
            require(timing.latency == 0 && timing.tail == 0, "Base CLAP instrument timing changed");
            std::array<float, 256> left{}, right{};
            const std::array events{
                ProcessorEvent{8, 0, 0x1234, 1, false, ProcessorEventKind::pitch_bend},
                ProcessorEvent{16, 60, 100, 2, true, ProcessorEventKind::note},
                ProcessorEvent{24, 1, 80, 3, false, ProcessorEventKind::controller},
                ProcessorEvent{40, 0, 55, 4, false, ProcessorEventKind::pressure},
                ProcessorEvent{96, 60, 0, 5, false, ProcessorEventKind::note}};
            processor->process({0, {0}, 120'000, 4, 4, false}, events, left, right);
            for (std::size_t i = 0; i < left.size(); ++i) {
                const float expected = i >= 16 && i < 96 ? 0.25f : 0.f;
                require(std::abs(left[i] - expected) < 1e-6f &&
                            std::abs(right[i] + expected * 0.5f) < 1e-6f,
                        "CLAP instrument note offsets or stereo output are wrong");
            }
            const auto first = decode_fixture(processor->capture());
            require(first.diagnostics.blocks == 1 && first.diagnostics.context_frame == 0 &&
                        first.diagnostics.transport_present == 1 &&
                        (first.diagnostics.transport_flags & CLAP_TRANSPORT_IS_PLAYING) &&
                        !(first.diagnostics.transport_flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) &&
                        first.diagnostics.transport_tempo == 120.0 &&
                        first.diagnostics.transport_tsig_num == 4 && first.diagnostics.transport_tsig_den == 4 &&
                        first.diagnostics.transport_playing == 1 && first.diagnostics.transport_looping == 0,
                    "CLAP transport state is wrong");
            require(first.diagnostics.note_ons == 1 && first.diagnostics.note_offs == 1 &&
                        first.diagnostics.clap_note_events == 2 &&
                        first.diagnostics.last_note_pitch == 60 && first.diagnostics.last_note_velocity == 100 &&
                        first.diagnostics.last_note_frame == 16 && first.diagnostics.last_note_off_frame == 96,
                    "CLAP note events are not exact");
            require(first.diagnostics.has_pitch_bend == 1 && first.diagnostics.last_pitch_bend == 0x1234 &&
                        first.diagnostics.last_pitch_bend_frame == 8 &&
                        first.diagnostics.has_cc == 1 && first.diagnostics.last_cc_number == 1 &&
                        first.diagnostics.last_cc == 80 && first.diagnostics.last_cc_frame == 24 &&
                        first.diagnostics.has_pressure == 1 && first.diagnostics.last_pressure == 55 &&
                        first.diagnostics.last_pressure_frame == 40 &&
                        first.diagnostics.midi_events >= 3,
                    "CLAP pitch bend, pressure or controller events are not exact");

            processor->process({72'000, {2880}, 90'000, 3, 4, true}, {}, left, right);
            const auto second = decode_fixture(processor->capture());
            const auto beat = static_cast<std::int64_t>(std::llround(3.0 * CLAP_BEATTIME_FACTOR));
            const auto seconds = static_cast<std::int64_t>(std::llround(1.5 * CLAP_SECTIME_FACTOR));
            require(second.diagnostics.blocks == 2 && second.diagnostics.context_frame == 72'000 &&
                        second.diagnostics.transport_present == 1 &&
                        (second.diagnostics.transport_flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) &&
                        (second.diagnostics.transport_flags & CLAP_TRANSPORT_IS_PLAYING) &&
                        second.diagnostics.transport_tempo == 90.0 &&
                        second.diagnostics.transport_tsig_num == 3 && second.diagnostics.transport_tsig_den == 4 &&
                        second.diagnostics.transport_looping == 1 && second.diagnostics.transport_playing == 1 &&
                        second.diagnostics.transport_beats == beat &&
                        second.diagnostics.transport_seconds == seconds &&
                        second.diagnostics.transport_bar_number == 1 &&
                        second.diagnostics.transport_bar_start == beat,
                    "CLAP transport beats, seconds, tempo or meter are wrong");

            const std::array held{ProcessorEvent{0, 60, 100, 6, true, ProcessorEventKind::note}};
            processor->process({72'256, {2889}, 90'000, 3, 4, true}, held, left, right);
            processor->reset();
            processor->process({72'512, {2898}, 90'000, 3, 4, true}, {}, left, right);
            require(std::ranges::all_of(left, [](float value) { return value == 0.f; }) &&
                        std::ranges::all_of(right, [](float value) { return value == 0.f; }),
                    "CLAP reset left a held note sounding");
            const auto reset = decode_fixture(processor->capture());
            require(reset.diagnostics.resets >= 2 && reset.diagnostics.note_offs >= 2,
                    "CLAP reset did not call the plug-in reset and release notes");
            processor->deactivate();
        }
        report("Exact CLAP notes, controls, transport, tempo, meter and reset passed.");

        // Exact in-block automation points and delivery through flush changes.
        {
            const auto effectDefaults = catalog.effect_defaults(effectType);
            const auto gain = std::ranges::find(effectProvider->parameters, "Gain", &ParameterDescriptor::label);
            require(gain != effectProvider->parameters.end(), "CLAP effect Gain parameter is missing");
            const auto gainIndex = static_cast<unsigned>(gain - effectProvider->parameters.begin());
            auto processor = effectProvider->create_processor(effectDefaults, {48'000, 256, 2, true});
            const auto timing = processor->activate();
            require(timing.latency == 0 && timing.tail == 0, "Base CLAP effect timing changed");
            std::array<float, 256> left{}, right{};
            left.fill(1.f);
            right.fill(-1.f);
            const std::array<ProcessorParameter, 3> points{{
                {0, gainIndex, 0.25}, {64, gainIndex, 0.75}, {192, gainIndex, 0.125}}};
            ProcessorContext context{1000, {100}, 120'000, 4, 4, false};
            context.parameters = std::span<const ProcessorParameter>(points);
            processor->process(context, {}, left, right);
            for (std::size_t i = 0; i < left.size(); ++i) {
                const float expected = i < 64 ? 0.25f : i < 192 ? 0.75f : 0.125f;
                require(std::abs(left[i] - expected) < 1e-6f && std::abs(right[i] + expected) < 1e-6f,
                        "CLAP automation points were not applied at exact frames");
            }
            const auto timed = decode_fixture(processor->capture());
            require(timed.diagnostics.param_events == 3 && timed.diagnostics.blocks == 1 &&
                        timed.diagnostics.context_frame == 1000 &&
                        timed.diagnostics.last_param_frame == 1192 &&
                        std::abs(timed.diagnostics.last_param_value - 0.125) < 1e-9,
                    "CLAP timed automation diagnostics are wrong");
            require(processor->deliver(gain->id, 0.5), "CLAP effect rejected a parameter delivery");
            left.fill(1.f);
            right.fill(-1.f);
            ProcessorContext next{1256, {125}, 120'000, 4, 4, false};
            processor->process(next, {}, left, right);
            require(std::abs(left[0] - 0.5f) < 1e-6f && std::abs(right[0] + 0.5f) < 1e-6f,
                    "CLAP delivered parameter did not reach the effect");
            processor->deactivate();
        }
        report("Exact CLAP automation points and parameter delivery passed.");

        // Latency compensation, clear, tail and bounds through variant copies.
        const auto withVariant = [&](const juce::File& source, const char* name, auto&& action) {
            const auto path = copy_variant(source, directory, name);
            const auto scan = clap::scan_isolated(path, {});
            require(scan.size() == 1, "CLAP fixture variant did not scan");
            auto variantCatalog = make_application_devices();
            clap::Host variantHost(variantCatalog);
            const auto type = variantHost.admit(scan.front());
            action(variantCatalog, variantHost, type);
        };
        withVariant(effect, "kj-clap-latency32-effect.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Latency effect was not admitted");
            const auto gain = std::ranges::find(provider->parameters, "Gain", &ParameterDescriptor::label);
            require(gain != provider->parameters.end(), "Latency effect Gain parameter missing");
            {
                auto processor = provider->create_processor(devices.effect_defaults(type), {48'000, 256, 2, true});
                const auto timing = processor->activate();
                require(timing.latency == 32 && timing.tail == 0, "CLAP latency32 timing is wrong");
                std::array<float, 256> left{}, right{};
                left.fill(1.f);
                right.fill(1.f);
                processor->process({0, {0}, 120'000, 4, 4, false}, {}, left, right);
                require(left[31] == 0.f && std::abs(left[32] - 0.5f) < 1e-6f,
                        "Latency effect did not delay its output by 32 frames");
                processor->clear();
                left.fill(0.f);
                right.fill(0.f);
                processor->process({256, {10}, 120'000, 4, 4, false}, {}, left, right);
                require(std::ranges::all_of(left, [](float value) { return value == 0.f; }),
                        "CLAP clear did not discard effect history");
                const auto cleared = decode_fixture(processor->capture());
                require(cleared.diagnostics.resets >= 2, "CLAP clear did not reset the plug-in");
                processor->deactivate();
            }
            {
                Session session(Project{"CLAP latency", 120'000, 1, {}}, devices);
                auto state = session.commit(0, std::array<Command, 3>{
                    AdmitAudioAsset{"Hit", impulse_stereo(480, 10, 0.25f, -0.125f)},
                    AddTrack{"Wet"}, AddTrack{"Dry"}}).state;
                const auto wet = state.project->tracks[0].id;
                const auto dry = state.project->tracks[1].id;
                state = session.commit(state.revision, std::array<Command, 3>{
                    SetTrackAudio{wet, {1}, {0}}, SetTrackAudio{dry, {1}, {0}},
                    AddInsert{wet.value, type, 0}}).state;
                ProcessorDomain domain;
                const auto signal = render_signal(*state.project, devices, domain);
                const auto& pcm = signal.audio.stereo;
                int nonZero = 0;
                int first = -1;
                int leftPeak = 0;
                int rightPeak = 0;
                for (std::size_t frame = 0; frame < pcm.size() / 2; ++frame) {
                    if (pcm[2 * frame] != 0 || pcm[2 * frame + 1] != 0) {
                        if (first < 0) first = static_cast<int>(frame);
                        ++nonZero;
                        leftPeak = std::max(leftPeak, std::abs(static_cast<int>(pcm[2 * frame])));
                        rightPeak = std::max(rightPeak, std::abs(static_cast<int>(pcm[2 * frame + 1])));
                    }
                }
                require(first == 10 && nonZero == 1 && leftPeak > 8000 && rightPeak > 4000 &&
                            std::abs(leftPeak * 2 - rightPeak * 4) <= 12,
                        "CLAP insert latency compensation did not align dry and wet paths");
                report("CLAP latency32 compensation aligned peak at frame " + juce::String(first));
            }
        });
        withVariant(effect, "kj-clap-tail.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Tail effect was not admitted");
            {
                auto processor = provider->create_processor(devices.effect_defaults(type), {48'000, 256, 2, true});
                const auto timing = processor->activate();
                require(timing.latency == 0 && timing.tail == 4800, "CLAP finite tail is wrong");
                processor->deactivate();
            }
            Session session(Project{"CLAP tail", 120'000, 1, {}}, devices);
            auto state = session.commit(0, std::array<Command, 3>{
                AdmitAudioAsset{"Hit", impulse_stereo(480, 0, 0.25f, -0.125f)},
                AddTrack{"Tail"}, AddTrack{"Unused"}}).state;
            const auto track = state.project->tracks[0].id;
            state = session.commit(state.revision, std::array<Command, 2>{
                SetTrackAudio{track, {1}, {0}}, AddInsert{track.value, type, 0}}).state;
            ProcessorDomain domain;
            const auto signal = render_signal(*state.project, devices, domain);
            require(signal.effect_tail_frames == 4800 && signal.audio.frame_count() > 1000,
                    "CLAP finite tail did not extend the render");
            bool delayed = false;
            for (std::size_t frame = 990; frame < std::min<std::size_t>(signal.audio.frame_count(), 1030); ++frame)
                delayed |= signal.audio.stereo[2 * frame] != 0;
            require(delayed, "CLAP tail effect did not sound after the item ended");
            report("CLAP finite tail extended playback to " + juce::String(static_cast<juce::int64>(signal.audio.frame_count())) + " frames.");
        });
        withVariant(effect, "kj-clap-infinite-tail.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Infinite-tail effect was not admitted");
            auto processor = provider->create_processor(devices.effect_defaults(type), {48'000, 256, 2, true});
            const auto timing = processor->activate();
            require(timing.tail == 48'000 * 5, "CLAP infinite tail did not use the five-second cutoff");
            processor->deactivate();
            report("CLAP infinite tail cutoff 240000 frames passed.");
        });
        withVariant(effect, "kj-clap-over-latency.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Over-latency effect was not admitted");
            rejects([&] {
                (void)provider->create_processor(devices.effect_defaults(type), {48'000, 256, 2, true});
            }, ErrorCode::io, "CLAP latency above the insert bound was accepted");
        });
        withVariant(effect, "kj-clap-over-tail.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Over-tail effect was not admitted");
            rejects([&] {
                (void)provider->create_processor(devices.effect_defaults(type), {48'000, 256, 2, true});
            }, ErrorCode::io, "CLAP tail above the time bound was accepted");
        });
        withVariant(instrument, "kj-clap-latency32-instrument.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.find(type);
            require(provider != nullptr, "Latency instrument was not admitted");
            auto processor = provider->create_processor(devices.defaults(type), {48'000, 256, 2, true});
            const auto timing = processor->activate();
            require(timing.latency == 32 && timing.tail == 0, "CLAP instrument latency32 timing is wrong");
            processor->deactivate();
        });
        withVariant(instrument, "kj-clap-over-latency-instrument.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.find(type);
            require(provider != nullptr, "Over-latency instrument was not admitted");
            rejects([&] {
                (void)provider->create_processor(devices.defaults(type), {48'000, 256, 2, true});
            }, ErrorCode::io, "CLAP instrument latency above the priming bound was accepted");
        });
        report("CLAP latency, clear, finite/infinite tail and bound refusals passed.");

        // Session workflow: stereo render, bypass, automation, checkpoints, persistence, presets, labels and export.
        const auto gainLabel = std::ranges::find(effectProvider->parameters, "Gain", &ParameterDescriptor::label);
        const auto levelLabel = std::ranges::find(instrumentProvider->parameters, "Level", &ParameterDescriptor::label);
        require(gainLabel != effectProvider->parameters.end() && levelLabel != instrumentProvider->parameters.end(),
                "CLAP fixture parameters are missing");
        const std::string gainId(gainLabel->id);
        const std::string levelId(levelLabel->id);
        Session session(Project{"CLAP workflow", 120'000, 1, {}}, catalog);
        auto state = session.commit(0, std::array<Command, 1>{AddTrack{"CLAP"}}).state;
        const auto track = state.project->tracks.front().id;
        state = session.commit(state.revision, std::array<Command, 1>{AssignInstrument{track, instrumentType}}).state;
        const auto withClip = session.commit(state.revision, std::array<Command, 1>{
            AddClip{track, "Phrase", {}, {1920}}});
        state = withClip.state;
        const auto clip = ClipId{withClip.created.front()};
        state = session.commit(state.revision, std::array<Command, 1>{
            AddNote{clip, {{0}, {960}, 60, 100}}}).state;
        state = session.commit(state.revision, std::array<Command, 1>{
            AddInsert{track.value, effectType, 0}}).state;
        const auto slot = state.project->tracks.front().inserts.front().id;

        ProcessorDomain domain;
        const auto dry = render_signal(*session.preview(state.revision, std::array<Command, 1>{
            BypassInsert{track.value, slot, true}}).state.project, catalog, domain);
        const auto wet = render_signal(*state.project, catalog, domain);
        const int dryPeak = peak16(dry), wetPeak = peak16(wet);
        require(dryPeak > 4000 && wetPeak > 1000 && std::abs(wetPeak * 2 - dryPeak) <= 8 &&
                    dry.audio.channels() == 2 && wet.audio.stereo[1] == -wet.audio.stereo[0] / 2,
                "CLAP instrument/effect stereo render or bypass is wrong");
        state = session.commit(state.revision, std::array<Command, 1>{
            SetInsertParameter{track.value, slot, gainId, 0.25}}).state;
        const auto edited = render_signal(*state.project, catalog, domain);
        require(std::abs(peak16(edited) * 4 - dryPeak) <= 12, "CLAP effect parameter edit did not reach render");
        state = session.commit(state.revision, std::array<Command, 1>{
            SetDeviceParameter{track, levelId, 0.5}}).state;
        const auto louder = render_signal(*state.project, catalog, domain);
        require(std::abs(peak16(louder) - 2 * peak16(edited)) <= 8, "CLAP instrument parameter edit did not reach render");
        report("CLAP stereo instrument/effect render, bypass and parameter edits passed.");

        DeviceState captured;
        {
            auto processor = instrumentProvider->create_processor(state.project->tracks.front().instrument,
                                                                  {48'000, 256, 2, true});
            processor->activate();
            std::array<float, 256> left{}, right{};
            processor->process({0, {0}, 120'000, 4, 4, false}, {}, left, right);
            captured = processor->capture();
            processor->deactivate();
        }
        require(captured.type == instrumentType && captured.parameters.empty() && captured.opaque.size() >= 120,
                "CLAP checkpoint state is invalid");
        const auto beforeCheckpoint = state;
        const auto checkpointed = session.commit(state.revision, std::array<Command, 1>{
            CheckpointDeviceState{track, captured}}).state;
        require(checkpointed.project->tracks.front().instrument == captured, "CLAP checkpoint was not stored");
        const auto checkpointAudio = render_signal(*checkpointed.project, catalog, domain);
        require(checkpointAudio.audio.stereo == louder.audio.stereo, "CLAP checkpoint changed the rendered sound");
        const auto undone = session.undo(checkpointed.revision);
        require(undone.project->tracks.front().instrument == beforeCheckpoint.project->tracks.front().instrument,
                "CLAP checkpoint undo lost device state");
        const auto redone = session.redo(undone.revision);
        require(redone.project->tracks.front().instrument == captured, "CLAP checkpoint redo lost device state");

        const auto projectPath = std::filesystem::path(directory.getChildFile("checkpoint.kj").getFullPathName().toWideCharPointer());
        ProjectStorage(projectPath).save(*redone.project);
        const auto reopened = load_project(projectPath);
        require(reopened.tracks.front().instrument == captured &&
                    reopened.tracks.front().inserts.front().state == redone.project->tracks.front().inserts.front().state,
                "CLAP project state did not round-trip");
        const auto reopenedAudio = render_signal(reopened, catalog, domain);
        require(reopenedAudio.audio.stereo == checkpointAudio.audio.stereo,
                "Reopened CLAP project rendered a different result");
        report("CLAP checkpoint, undo/redo, save and reopen preserved audio and state.");

        // Presets and labels.
        const auto instrumentPreset = presets->save("CLAP Lead", false, redone.project->tracks.front().instrument);
        const auto effectPreset = presets->save("CLAP Gain", true, redone.project->tracks.front().inserts.front().state);
        require(presets->find(instrumentPreset.id).state == redone.project->tracks.front().instrument &&
                    presets->find(effectPreset.id).state == redone.project->tracks.front().inserts.front().state,
                "CLAP presets did not keep their state");
        Session applied(Project{"CLAP presets", 120'000, 1, {}}, catalog);
        auto appliedState = applied.commit(0, std::array<Command, 1>{AddTrack{"Preset target"}}).state;
        const auto target = appliedState.project->tracks.front().id;
        appliedState = applied.commit(appliedState.revision, std::array<Command, 1>{
            AssignInstrument{target, instrumentType}}).state;
        appliedState = applied.commit(appliedState.revision, std::array<Command, 1>{
            ApplyDevicePreset{target, instrumentPreset.id}}).state;
        appliedState = applied.commit(appliedState.revision, std::array<Command, 1>{
            AddInsert{target.value, effectType, 0}}).state;
        const auto targetSlot = appliedState.project->tracks.front().inserts.front().id;
        appliedState = applied.commit(appliedState.revision, std::array<Command, 1>{
            ApplyInsertPreset{target.value, targetSlot, effectPreset.id}}).state;
        require(appliedState.project->tracks.front().instrument == redone.project->tracks.front().instrument &&
                    appliedState.project->tracks.front().inserts.front().state == redone.project->tracks.front().inserts.front().state &&
                    appliedState.project->tracks.front().instrument_tags.preset.text == "CLAP Lead" &&
                    appliedState.project->tracks.front().inserts.front().tags.preset.text == "CLAP Gain",
                "CLAP presets did not apply to another project");
        appliedState = applied.commit(appliedState.revision, std::array<Command, 2>{
            SetDeviceLabel{target, "Lead sound"}, SetInsertLabel{target.value, targetSlot, "Gain stage"}}).state;
        const auto& deviceLabel = appliedState.project->tracks.front().instrument_tags.label;
        const auto& insertLabel = appliedState.project->tracks.front().inserts.front().tags.label;
        require(deviceLabel.text == "Lead sound" && insertLabel.text == "Gain stage" &&
                    deviceLabel.mark == settings_mark(appliedState.project->tracks.front().instrument) &&
                    insertLabel.mark == settings_mark(appliedState.project->tracks.front().inserts.front().state,
                                                      appliedState.project->tracks.front().inserts.front().value),
                "CLAP labels did not record their state");
        appliedState = applied.commit(appliedState.revision, std::array<Command, 1>{
            SetInsertParameter{target.value, targetSlot, gainId, 0.75}}).state;
        require(appliedState.project->tracks.front().inserts.front().tags.label.text == "Gain stage" &&
                    !(appliedState.project->tracks.front().inserts.front().tags.label.mark ==
                      settings_mark(appliedState.project->tracks.front().inserts.front().state,
                                    appliedState.project->tracks.front().inserts.front().value)),
                "CLAP label did not become outdated after a parameter edit");
        appliedState = applied.commit(appliedState.revision, std::array<Command, 1>{
            SetDeviceParameter{target, levelId, 0.4}}).state;
        require(!(appliedState.project->tracks.front().instrument_tags.label.mark ==
                  settings_mark(appliedState.project->tracks.front().instrument)),
                "CLAP instrument label did not become outdated");
        report("CLAP presets, preset tags and outdated labels passed.");

        // Missing provider keeps state and refuses production output.
        auto unavailable = make_application_devices();
        Session missing(reopened, unavailable);
        const auto renamed = missing.commit(0, std::array<Command, 1>{RenameTrack{track, "Missing"}}).state;
        const auto missingPath = std::filesystem::path(directory.getChildFile("unavailable.kj").getFullPathName().toWideCharPointer());
        ProjectStorage(missingPath).save(*renamed.project);
        require(load_project(missingPath).tracks.front().instrument == captured,
                "Missing CLAP provider lost the saved state");
        ProcessorDomain missingDomain;
        rejects([&] {
            (void)render_production_signal(reopened, RenderConfig{48'000, {}, true, &missingDomain}, unavailable);
        }, ErrorCode::missing, "Missing CLAP provider produced output");
        report("Missing CLAP provider state preservation and render refusal passed.");

        // Offline WAV export and deterministic double render.
        const auto destination = select_wave_destination(
            std::filesystem::path(directory.getChildFile("offline.wav").getFullPathName().toWideCharPointer()));
        ExportControl exportControl;
        const auto exported = export_wave(reopened, RenderConfig{48'000, {}, true, &domain}, catalog,
                                          destination, false, exportControl);
        require(exported.frames == reopenedAudio.audio.frame_count() && exported.channels == 2 &&
                    std::filesystem::file_size(destination.path()) > 44,
                "CLAP stereo WAV export failed");
        ProcessorDomain domain2;
        const auto repeat = render_signal(reopened, catalog, domain2);
        require(repeat.audio.stereo == reopenedAudio.audio.stereo,
                "CLAP deterministic double render differed");
        report("CLAP offline WAV export and deterministic double render passed.");

        // Automation lane points are exact and independent of host block partitions.
        Session automation(Project{"CLAP automation", 120'000, 1, {}}, catalog);
        auto automated = automation.commit(0, std::array<Command, 3>{
            AdmitAudioAsset{"Tone", constant_stereo(4800, 0.5f, -0.25f)},
            AddTrack{"Automated"}, AddTrack{"Unused"}}).state;
        const auto autoTrack = automated.project->tracks[0].id;
        automated = automation.commit(automated.revision, std::array<Command, 2>{
            SetTrackAudio{autoTrack, {1}, {0}}, AddInsert{autoTrack.value, effectType, 0}}).state;
        const auto autoSlot = automated.project->tracks.front().inserts.front().id;
        automated = automation.commit(automated.revision, std::array<Command, 1>{
            SetAutomation{autoTrack.value, autoSlot, gainId, {{{0}, 0}, {{192}, 1000}}}}).state;
        const auto reference = render_blocks(*automated.project, catalog, 256);
        require(!reference.empty() && std::abs(reference[0]) < std::abs(reference.back()) + 1,
                "CLAP automation reference is empty");
        bool varied = false;
        for (std::size_t i = 2; i < reference.size(); i += 2)
            if (reference[i] != reference[0]) { varied = true; break; }
        require(varied, "CLAP automation lane did not change the output");
        for (const std::size_t block : {std::size_t{64}, std::size_t{97}, std::size_t{128}}) {
            const auto other = render_blocks(*automated.project, catalog, block);
            require(other == reference, "CLAP timed automation depends on host block partition");
        }
        report("CLAP exact automation points are block-partition independent (" +
               juce::String(static_cast<int>(reference.size() / 2)) + " frames).");

        // CPU load of a deliberately slow CLAP effect.
        withVariant(effect, "kj-clap-busy.clap", [&](DeviceCatalog& devices, clap::Host&, const std::string& type) {
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Busy effect was not admitted");
            const auto previous = juce::SystemStats::getEnvironmentVariable("KJ_TEST_CLAP_BUSY_US", {});
            require(SetEnvironmentVariableW(L"KJ_TEST_CLAP_BUSY_US", L"2000") != 0, "Cannot set busy fixture time");
            struct Restore { juce::String value; ~Restore() {
                SetEnvironmentVariableW(L"KJ_TEST_CLAP_BUSY_US", value.isEmpty() ? nullptr : value.toWideCharPointer());
            } } restore{previous};
            Session loadSession(Project{"CLAP load", 120'000, 1, {}}, devices);
            auto loadState = loadSession.commit(0, std::array<Command, 3>{
                AdmitAudioAsset{"Tone", constant_stereo(48'000, 0.5f, -0.5f)},
                AddTrack{"Busy"}, AddTrack{"Unused"}}).state;
            const auto busyTrack = loadState.project->tracks[0].id;
            loadState = loadSession.commit(loadState.revision, std::array<Command, 2>{
                SetTrackAudio{busyTrack, {1}, {0}}, AddInsert{busyTrack.value, type, 0}}).state;
            const auto busySlot = loadState.project->tracks.front().inserts.front().id;
            ProcessorDomain liveDomain;
            ui::DeviceHosting hosting;
            hosting.observe(*loadState.project, devices);
            const auto requests = hosting.prepare(*loadState.project, nullptr, 48'000);
            auto plan = std::make_shared<PlaybackPlan>(
                prepare_playback(*loadState.project, 48'000, devices, {}, false, &liveDomain, requests));
            auto mix = prepare_mix(*loadState.project, *plan, true);
            hosting.measure(mix, *plan, *loadState.project);
            hosting.published(*plan, *loadState.project, devices);
            auto scratch = std::make_unique<MixScratch>();
            std::array<float, 512> left{}, right{};
            for (int i = 0; i < 80; ++i) {
                ++scratch->callback;
                scratch->available_nanos = std::uint64_t{512} * 1'000'000'000 / 48'000;
                scratch->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
                for (std::size_t at = 0; at < 512; at += playback_block) {
                    require(mix_stereo(*plan, mix, static_cast<std::uint64_t>(i) * 512 + at,
                                       std::span(left).subspan(at, playback_block),
                                       std::span(right).subspan(at, playback_block), *scratch),
                            "CLAP live mix failed");
                }
            }
            const auto load = hosting.load(busyTrack.value, busySlot);
            require(load && load->average > 0.1f && load->worst >= load->average,
                    "CLAP CPU load meter did not report the busy effect");
            report("CLAP busy effect CPU load average=" + juce::String(load->average, 3) +
                   " worst=" + juce::String(load->worst, 3) + ".");
            hosting.clear();
        });
        report("PASS CLAP workflow.");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}
