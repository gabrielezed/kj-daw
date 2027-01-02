// MIX-013 (#332): desktop verification of the phase panel, job, cancel, close during analysis and stale marking.
#include "workspace/Workspace.hpp"
#include "workspace/PhasePanel.hpp"

#include <kj/asset_media.hpp>
#include <kj/phase.hpp>

#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <thread>

namespace kj::ui {
namespace {

constexpr unsigned phase_rate = 48'000;

void need(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<float> drums(std::size_t frames, double tone, unsigned seed) {
    std::vector<float> result(frames);
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> noise(-1, 1), late(-600, 600);
    for (double at = 2000; at < static_cast<double>(frames); at += phase_rate / 2.0 + late(random))
        for (std::size_t i = 0; i < static_cast<std::size_t>(phase_rate / 4) && static_cast<std::size_t>(at) + i < frames; ++i) {
            const auto t = static_cast<double>(i) / phase_rate;
            result[static_cast<std::size_t>(at) + i] += static_cast<float>(
                0.4 * std::sin(2 * std::numbers::pi * tone * t) * std::exp(-t / 0.06) +
                0.35 * noise(random) * std::exp(-t / 0.04));
        }
    return result;
}

std::vector<float> delayed(const std::vector<float>& source, int delay, bool invert) {
    std::vector<float> result(source.size());
    for (std::size_t i = 0; i < source.size(); ++i) {
        const auto value = i >= static_cast<std::size_t>(std::max(0, delay)) ? source[i - static_cast<std::size_t>(std::max(0, delay))] : 0.0f;
        result[i] = invert ? -0.85f * value : value;
    }
    return result;
}

std::shared_ptr<const AudioAssetContent> content(const std::vector<float>& samples) {
    return AssetMedia::create(phase_rate, 1, samples);
}

AudioAsset asset(AudioAssetId id, const char* name, const std::shared_ptr<const AudioAssetContent>& samples) {
    return {id, name, samples->metadata(), samples, AssetAvailability::available, {}};
}

Project grid_project(std::size_t frames, int mics) {
    constexpr std::size_t pad = 200, delay = 48;
    const auto source = drums(frames, 195, 11);
    std::vector<float> file_a(pad + frames + pad, 0.0f), file_b(pad + delay + frames + pad, 0.0f);
    std::copy(source.begin(), source.end(), file_a.begin() + pad);
    for (std::size_t i = 0; i < frames; ++i) file_b[pad + delay + i] = -0.85f * source[i];
    const auto other = drums(frames, 55, 12);
    std::vector<float> file_c(pad + frames + pad, 0.0f);
    std::copy(other.begin(), other.end(), file_c.begin() + pad);
    auto first = content(file_a), second = content(file_b), third = content(file_c);
    Project project{"Phase verification", 120'000, 1000, {}};
    project.assets.push_back(asset({1}, "Top", first));
    project.assets.push_back(asset({2}, "Bottom", second));
    project.assets.push_back(asset({3}, "Kick", third));
    project.next_asset_id = 4;
    Track kit;
    kit.id = {1};
    kit.name = "Kit";
    kit.role = TrackRole::instrument;
    project.tracks.push_back(kit);
    std::uint64_t region_id = 100;
    for (int index = 0; index < mics; ++index) {
        Track mic;
        mic.id = {static_cast<std::uint64_t>(index + 2)};
        mic.name = "Mic " + std::to_string(index + 1);
        mic.role = TrackRole::microphone;
        mic.parent = {1};
        mic.output = {1};
        const auto asset_id = static_cast<std::uint64_t>(index % 3 + 1);
        mic.regions.push_back({{region_id++}, {asset_id}, {0}, pad, static_cast<std::uint64_t>(frames)});
        project.tracks.push_back(std::move(mic));
    }
    Track scratch;
    scratch.id = {static_cast<std::uint64_t>(mics + 2)};
    scratch.name = "Scratch";
    project.tracks.push_back(scratch);
    project.markers.push_back({{900}, "Verse", {960}, {1920}});
    project.markers.push_back({{901}, "Chorus", {2880}, {1920}});
    return project;
}

bool save_png(const juce::File& file, const juce::Image& image) {
    if (!image.isValid()) return false;
    if (file.existsAsFile() && !file.deleteFile()) return false;
    auto stream = file.createOutputStream();
    if (!stream) return false;
    juce::PNGImageFormat png;
    return png.writeImageToStream(image, *stream);
}

} // namespace

int Workspace::verify_phase(const juce::File& folder) {
    const auto log = folder.getChildFile("phase-verification.txt");
    try {
        if (!folder.isDirectory()) folder.createDirectory();
        need(folder.isDirectory(), "Missing phase verification directory");
        setSize(1280, 800);
        state.replace(grid_project(phase_rate * 2, 3));
        state.selection.track = {1};
        show_phase();
        need(phase_panel != nullptr, "Phase panel did not open");
        phase_panel->quickMicrophonesForTest();
        need(phase_panel->selectedTrackCount() == 3, "The parent's microphones were not all chosen");
        phase_panel->selectPair({2}, {3});
        phase_panel->useTicksForTest({0}, {1920});
        const auto revision = state.view.revision;
        const auto dirty = state.dirty();
        const auto undo = state.history_available(false);
        need(phase_panel->startAnalysisForTest(), "Could not start phase analysis");
        bool saw_progress = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < deadline) {
            live.tick();
            phase_panel->refreshNow();
            const auto value = phase_panel->progress();
            if (value > 0.0 && value < 1.0) saw_progress = true;
            if (!phase_panel->runningForTest() && phase_panel->result()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        need(phase_panel->result() != nullptr, "Phase analysis did not finish");
        need(phase_panel->progress() == 1.0, "Progress did not reach the end");
        (void) saw_progress;
        need(state.view.revision == revision && state.dirty() == dirty && state.history_available(false) == undo,
             "Analyzing changed revision, dirty state or undo");
        const auto& result = *phase_panel->result();
        need(result.tracks.size() == 3 && result.pairs.size() == 3, "Unexpected track or pair count");
        const auto bad = std::ranges::find_if(result.pairs, [](const PhasePairResult& pair) {
            return pair.from.value == 2 && pair.to.value == 3;
        });
        need(bad != result.pairs.end() && !bad->measurements.empty(), "Missing pair measurement");
        const auto measured = bad->measurements.front();
        need(measured.clear && measured.heard_inverted, "Inverted delayed pair was not clear and opposite");
        need(std::abs(measured.recorded_delay_frames - 48.0) <= 1.0, "Delay outside one frame");
        need(measured.curve_requested && measured.curve.bands.size() == 31, "Curve missing for the chosen pair");
        need(std::ranges::any_of(measured.curve.bands, [](const PhaseBand& band) { return band.assessable; }),
             "No band of the curve is assessable");

        // Keyboard arrows move between the pairs, in the order shown.
        const auto first_pair = result.pairs.front();
        phase_panel->selectPair(first_pair.from, first_pair.to);
        need(result.pairs.size() >= 2, "Not enough pairs to check keyboard navigation");
        need(phase_panel->pressKeyForTest(juce::KeyPress::rightKey), "Right arrow did not move to the next pair");
        need(phase_panel->selectedPair() == std::pair<std::uint64_t, std::uint64_t>{result.pairs[1].from.value, result.pairs[1].to.value},
             "Right arrow chose the wrong pair");
        need(phase_panel->pressKeyForTest(juce::KeyPress::leftKey), "Left arrow did not move back");
        need(phase_panel->selectedPair() == std::pair<std::uint64_t, std::uint64_t>{first_pair.from.value, first_pair.to.value},
             "Left arrow chose the wrong pair");
        phase_panel->selectPair({2}, {3});

        // Screenshots in both themes.
        dark = true;
        change_theme();
        need(save_png(folder.getChildFile("phase-dark.png"),
                      phase_panel->createComponentSnapshot(phase_panel->getLocalBounds(), true, 1.0f)),
             "Could not capture the dark phase panel");
        dark = false;
        change_theme();
        need(save_png(folder.getChildFile("phase-light.png"),
                      phase_panel->createComponentSnapshot(phase_panel->getLocalBounds(), true, 1.0f)),
             "Could not capture the light phase panel");
        dark = true;
        change_theme();

        // Save to Relations uses existing operations and does not happen before pressing.
        need(state.view.project->relations.empty(), "Analysis changed relations by itself");
        phase_panel->pressSaveForTest();
        phase_panel->refreshNow();
        need(state.view.project->relations.size() == 1, "Save to Relations did not add one relation");
        const auto& relation = state.view.project->relations.front();
        need(relation.kind == RelationKind::same_source && relation.measured.has_value(), "Relation was not measured");
        need(std::abs(relation.measured->delay_us - measured.recorded_delay_us) <= 1,
             "Saved relation delay differs from the measurement");
        need(relation.measured->inverted == measured.inverted, "Saved relation polarity differs");
        state.history(false);
        need(state.view.project->relations.empty(), "Undo did not remove the saved relation");

        // Invert Polarity uses tracks.set-polarity only when pressed and marks the result out of date.
        need(!state.view.project->tracks[2].mix.inverted, "Polarity started inverted");
        phase_panel->pressInvertForTest();
        phase_panel->refreshNow();
        need(state.view.project->tracks[2].mix.inverted, "Invert Polarity did not turn the track over");
        need(phase_panel->stale(), "Inverting an analyzed track did not mark the result out of date");
        state.history(false);
        phase_panel->refreshNow();
        need(!state.view.project->tracks[2].mix.inverted && !phase_panel->stale(),
             "Undo did not restore the analyzed track and current result");

        // An edit elsewhere does not mark it; an edit of an analyzed track does and starts no analysis.
        state.commit(std::array<Command, 1>{Command{SetTrackGain{TrackId{5}, -200}}}, state.view.revision);
        phase_panel->refreshNow();
        need(!phase_panel->stale(), "An edit elsewhere marked the result out of date");
        const auto before_edit = phase_panel->result();
        state.commit(std::array<Command, 1>{Command{SetTrackGain{TrackId{2}, -300}}}, state.view.revision);
        phase_panel->refreshNow();
        need(phase_panel->stale(), "An edit of an analyzed track did not mark the result out of date");
        need(phase_panel->result() == before_edit && phase_panel->job().empty(),
             "An edit started a new analysis by itself");

        // Analyze the edited project, then Align through the public operation and check again.
        need(phase_panel->startAnalysisForTest(), "Could not start the analysis before aligning");
        const auto align_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < align_deadline) {
            live.tick();
            phase_panel->refreshNow();
            if (!phase_panel->runningForTest() && phase_panel->result() && !phase_panel->stale()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        need(phase_panel->result() && !phase_panel->stale(), "The edited project did not analyze");
        const auto align_before = *state.view.project;
        phase_panel->pressAlignForTest();
        phase_panel->refreshNow();
        need(*state.view.project != align_before, "Align did not change the track");
        need(state.view.project->tracks[2].regions.front().offset == 248, "Align did not move the offset by -delay");
        need(phase_panel->stale(), "Align did not mark the result out of date");
        need(phase_panel->job().empty(), "Align started an analysis by itself");
        const auto after_align = analyze_phase(*state.view.project, PhaseRequest{{TrackId{2}, TrackId{3}}, TrackId{2},
            {Tick{0}, Tick{1920}}, state.view.revision, {{TrackId{2}, TrackId{3}}}});
        need(!after_align.pairs.empty() && !after_align.pairs.front().measurements.empty(), "No measurement after Align");
        need(std::abs(after_align.pairs.front().measurements.front().heard_delay_frames) <= 1.0,
             "Alignment did not bring the pair within one frame");
        state.history(false);
        phase_panel->refreshNow();
        need(*state.view.project == align_before, "Undo did not restore the project after Align");

        // Cancel stops a running job and leaves the project alone.
        state.replace(grid_project(phase_rate * 6, 8));
        state.selection.track = {1};
        phase_panel->refreshNow();
        phase_panel->quickMicrophonesForTest();
        phase_panel->selectPair({}, {});
        phase_panel->useTicksForTest({0}, {11520});
        const auto cancel_revision = state.view.revision;
        need(phase_panel->startAnalysisForTest(), "Could not start the job to cancel");
        const auto running_job = phase_panel->job();
        need(!running_job.empty(), "The job id is empty");
        phase_panel->cancelForTest();
        for (int i = 0; i < 3000 && phase_panel->runningForTest(); ++i) {
            live.tick();
            phase_panel->refreshNow();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        need(!phase_panel->runningForTest(), "Cancel did not stop the job");
        need(state.view.revision == cancel_revision, "Cancel changed the revision");
        need(!state.shared_phase.has_value() && phase_panel->result() == nullptr, "Cancel published a result");

        // Edit during analysis: the job finishes from its immutable snapshot and the result is out of date.
        need(phase_panel->startAnalysisForTest(), "Could not start the edited analysis");
        const auto analyzed_revision = state.view.revision;
        state.commit(std::array<Command, 1>{Command{SetTrackGain{TrackId{2}, -300}}}, state.view.revision);
        const auto deadline_two = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < deadline_two) {
            live.tick();
            phase_panel->refreshNow();
            if (!phase_panel->runningForTest() && phase_panel->result()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        need(phase_panel->result() != nullptr, "The edited analysis did not finish");
        need(phase_panel->result()->revision == analyzed_revision, "The job did not keep its analyzed revision");
        need(phase_panel->stale(), "An edit during analysis left the result current");
        need(phase_panel->job().empty(), "An edit during analysis started another job");

        // Closing the project clears the shared result and cancels the job.
        need(phase_panel->startAnalysisForTest(), "Could not start the closing analysis");
        state.replace(Project{"Closed", 120'000, 1, {}});
        live.tick();
        phase_panel->refreshNow();
        need(!state.shared_phase.has_value() && phase_panel->result() == nullptr, "Closing kept the shared phase result");
        need(!phase_panel->runningForTest() && phase_panel->job().empty(), "Closing left the job running");

        // At 24 tracks the grid and its labels remain readable in both themes.
        state.replace(grid_project(phase_rate * 2, 24));
        state.selection.track = {1};
        phase_panel->refreshNow();
        phase_panel->quickMicrophonesForTest();
        need(phase_panel->selectedTrackCount() == 24, "The 24 microphones were not all chosen");
        phase_panel->useTicksForTest({0}, {1920});
        phase_panel->selectPair({2}, {3});
        need(phase_panel->startAnalysisForTest(), "Could not start the 24-track analysis");
        const auto many_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < many_deadline) {
            live.tick();
            phase_panel->refreshNow();
            if (!phase_panel->runningForTest() && phase_panel->result()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        need(phase_panel->result() != nullptr, "The 24-track analysis did not finish");
        need(phase_panel->result()->tracks.size() == 24 && phase_panel->result()->pairs.size() == 276,
             "The 24-track analysis did not cover every pair");
        need(phase_panel->gridCellForTest() >= 8, "The pair grid is too small to read with 24 tracks");
        dark = true;
        change_theme();
        need(save_png(folder.getChildFile("phase-24-dark.png"),
                      phase_panel->createComponentSnapshot(phase_panel->getLocalBounds(), true, 1.0f)),
             "Could not capture the 24-track dark phase panel");
        dark = false;
        change_theme();
        need(save_png(folder.getChildFile("phase-24-light.png"),
                      phase_panel->createComponentSnapshot(phase_panel->getLocalBounds(), true, 1.0f)),
             "Could not capture the 24-track light phase panel");
        dark = true;
        change_theme();

        log.replaceWithText("PASS: phase panel, progress, cancel, close and edit during analysis, keyboard, save to relations, invert polarity, readable 24-track grid and both theme screenshots.");
        return 0;
    } catch (const std::exception& error) {
        log.replaceWithText("FAIL: " + juce::String(error.what()));
        std::cerr << "Phase verification: " << error.what() << '\n';
        return 1;
    }
}

int Workspace::verify_phase_live(const juce::File& folder) {
    try {
        if (!folder.isDirectory()) folder.createDirectory();
        need(folder.isDirectory(), "Missing phase live verification directory");
        setSize(1280, 800);
        state.replace(grid_project(phase_rate * 4, 6));
        setSize(1280, 800);
        dispatch(live_enable);
        need(live.enabled(), "Could not enable the local live endpoint");
        {
            std::ostringstream expected;
            PhaseRequest request;
            request.tracks = {TrackId{2}, TrackId{3}};
            request.reference = TrackId{2};
            request.range = {Tick{0}, Tick{7680}};
            request.revision = state.view.revision;
            request.curves = {{TrackId{2}, TrackId{3}}};
            write_phase_result(expected, analyze_phase(*state.view.project, request));
            folder.getChildFile("expected.json").replaceWithText(expected.str());
        }
        need(folder.getChildFile("ready").create().wasOk(), "Could not announce the phase live endpoint");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        while (std::chrono::steady_clock::now() < deadline) {
            live.tick();
            if (const auto pending = live.pending()) live.decide(pending->ticket, true, true);
            if (folder.getChildFile("stop").existsAsFile()) return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "Phase live verification: " << error.what() << '\n';
        return 1;
    }
}

} // namespace kj::ui
