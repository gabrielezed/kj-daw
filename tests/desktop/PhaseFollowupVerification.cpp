// MIX-013 (#332): follow-up desktop verification for the reviewed phase panel, its align preview and live job lifecycle.
#include "workspace/Workspace.hpp"
#include "workspace/PhasePanel.hpp"

#include <kj/asset_media.hpp>
#include <kj/phase.hpp>

#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace kj::ui {
namespace {

constexpr unsigned followup_rate = 48'000;

std::string utf8(const char8_t* text) { return std::string(reinterpret_cast<const char*>(text)) + std::string(); }

void need(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<float> followup_drums(std::size_t frames, double tone, unsigned seed) {
    std::vector<float> result(frames);
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> noise(-1, 1), late(-600, 600);
    for (double at = 2000; at < static_cast<double>(frames); at += followup_rate / 2.0 + late(random))
        for (std::size_t i = 0; i < static_cast<std::size_t>(followup_rate / 4) && static_cast<std::size_t>(at) + i < frames; ++i) {
            const auto t = static_cast<double>(i) / followup_rate;
            result[static_cast<std::size_t>(at) + i] += static_cast<float>(
                0.4 * std::sin(2 * std::numbers::pi * tone * t) * std::exp(-t / 0.06) +
                0.35 * noise(random) * std::exp(-t / 0.04));
        }
    return result;
}

std::shared_ptr<const AudioAssetContent> content(const std::vector<float>& samples) {
    return AssetMedia::create(followup_rate, 1, samples);
}

AudioAsset asset(AudioAssetId id, const char* name, const std::shared_ptr<const AudioAssetContent>& samples) {
    return {id, name, samples->metadata(), samples, AssetAvailability::available, {}};
}

// Three padded one-second recordings: A (reference), B (the same drum 48 frames later) and C (an unrelated drum).
struct FixtureAudio {
    std::shared_ptr<const AudioAssetContent> a, b, c;
    std::uint64_t frames{};

    FixtureAudio() {
        constexpr std::size_t pad = 480, delay = 48, content_frames = 48'000;
        const auto source = followup_drums(content_frames, 195, 31);
        const auto other = followup_drums(content_frames, 55, 32);
        std::vector<float> file_a(pad + content_frames + pad, 0.0f);
        std::vector<float> file_b(pad + delay + content_frames + pad, 0.0f);
        std::vector<float> file_c(pad + content_frames + pad, 0.0f);
        std::copy(source.begin(), source.end(), file_a.begin() + pad);
        std::copy(source.begin(), source.end(), file_b.begin() + pad + delay);
        std::copy(other.begin(), other.end(), file_c.begin() + pad);
        a = content(file_a);
        b = content(file_b);
        c = content(file_c);
        frames = pad + content_frames + pad;
    }
};

Project accented_project(int mics, const FixtureAudio& audio) {
    Project project{utf8(u8"Batteria – Città"), 120'000, 1000, {}};
    project.assets.push_back(asset({1}, "Batteria A", audio.a));
    project.assets.push_back(asset({2}, "Batteria B", audio.b));
    project.assets.push_back(asset({3}, "Batteria C", audio.c));
    project.next_asset_id = 4;
    Track kit;
    kit.id = {1};
    kit.name = utf8(u8"Batteria – Città");
    kit.role = TrackRole::instrument;
    project.tracks.push_back(kit);
    const std::vector<std::string> names{
        utf8(u8"Rullante «Alto»"), utf8(u8"Cassa — È"), utf8(u8"Piatto Türk"), utf8(u8"Pedale Città"),
        utf8(u8"Hi-Hat · Sì"), utf8(u8"Tom “Basso”"), utf8(u8"Overhead – Nord"), utf8(u8"Overhead – Sud")};
    for (int index = 0; index < mics; ++index) {
        Track mic;
        mic.id = {static_cast<std::uint64_t>(index + 2)};
        mic.name = names[static_cast<std::size_t>(index) % names.size()];
        mic.role = TrackRole::microphone;
        mic.parent = {1};
        mic.output = {1};
        std::uint64_t asset_id = index % 2 == 0 ? 1 : 2;
        if (index == 2) {
            asset_id = 1;
            mic.mix.inverted = true;
        } else if (index == 3 || (index >= 4 && index % 4 == 3)) {
            asset_id = 3;
        }
        mic.regions.push_back({{static_cast<std::uint64_t>(100 + index)}, {asset_id}, {0}, 0, audio.frames});
        project.tracks.push_back(std::move(mic));
    }
    project.markers.push_back({{900}, utf8(u8"Intro – Velocità"), {0}, {480}});
    project.markers.push_back({{901}, utf8(u8"Ritornello «È»"), {480}, {960}});
    return project;
}

// One reference item overlapping two takes with different shifts (-48 and -120 frames).
Project ambiguous_project() {
    constexpr std::size_t frames = 60'000;
    std::mt19937 random(77);
    std::uniform_real_distribution<float> noise(-0.3f, 0.3f);
    std::vector<float> samples(frames);
    for (auto& sample : samples) sample = noise(random);
    auto shared = content(samples);
    Project project{utf8(u8"Ambiguità – Doppia"), 120'000, 1000, {}};
    project.assets.push_back(asset({1}, "Sorgente", shared));
    project.next_asset_id = 2;
    Track reference;
    reference.id = {1};
    reference.name = utf8(u8"Référence");
    reference.regions.push_back({{100}, {1}, {0}, 1000, 48'000});
    Track target;
    target.id = {2};
    target.name = utf8(u8"Cible");
    target.regions.push_back({{101}, {1}, {0}, 1048, 24'000});
    target.regions.push_back({{102}, {1}, {960}, 25'120, 24'000});
    project.tracks.push_back(std::move(reference));
    project.tracks.push_back(std::move(target));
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

int Workspace::verify_phase_jobs(const juce::File& folder) {
    const auto log = folder.getChildFile("phase-jobs.txt");
    try {
        if (!folder.isDirectory()) folder.createDirectory();
        need(folder.isDirectory(), "Missing phase jobs verification directory");
        const FixtureAudio audio;
        state.replace(accented_project(2, audio));
        PhaseRequest request;
        request.tracks = {TrackId{2}, TrackId{3}};
        request.reference = TrackId{2};
        request.range = {Tick{0}, Tick{1920}};
        request.revision = state.view.revision;
        const auto started = live.start_phase(state.view.project, request, "You", false);
        need(!started.empty(), "Could not start the musician phase job");
        live.revoke();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            live.tick();
            if (state.shared_phase && state.shared_phase->result) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        need(state.shared_phase && state.shared_phase->result,
             "Revoking clients cancelled the musician's phase job or lost its result");
        need(state.shared_phase->startedBy == "You" && !state.shared_phase->agent,
             "The musician's shared phase result lost its author");
        need(state.shared_phase->result->pairs.size() == 1, "The musician's phase result is incomplete");

        // Replacing the project cancels a job of the previous generation.
        const auto before_replace = live.start_phase(state.view.project, request, "You", false);
        state.replace(accented_project(2, audio));
        live.tick();
        bool gone = false;
        try {
            (void) live.phase_status(before_replace);
        } catch (const Error&) {
            gone = true;
        }
        need(gone, "A phase job of the previous project generation survived the replacement");

        // A full kept-job table refuses new work and keeps the oldest job reachable instead of dropping it.
        auto next = request;
        next.revision = state.view.revision;
        std::vector<std::string> jobs{started};
        const auto await_job = [&](const std::string& id) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (std::chrono::steady_clock::now() < until) {
                const auto info = live.phase_status(id);
                if (info.state != AudioJobState::queued && info.state != AudioJobState::running) return info;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            throw std::runtime_error("A phase job did not finish while filling the queue");
        };
        const auto kept_target = static_cast<int>(AudioJobs::entry_limit) - 1;
        for (int index = 0; index < kept_target; ++index) {
            const auto id = live.start_phase(state.view.project, next, "You", false);
            const auto info = await_job(id);
            need(info.state == AudioJobState::completed, "A fill phase job did not complete");
            jobs.push_back(id);
        }
        bool refused = false;
        try {
            live.start_phase(state.view.project, next, "You", false);
        } catch (const Error& error) {
            refused = error.code == ErrorCode::limit && std::string(error.what()).find("kept") != std::string::npos;
        }
        need(refused, "A full phase job queue was not refused with a clear limit error");
        const auto oldest = live.phase_status(jobs.front());
        need(oldest.id == jobs.front(), "The oldest phase job was silently forgotten when the queue filled");
        for (const auto& id : jobs) {
            try {
                live.cancel_phase(id);
            } catch (const Error&) {
            }
        }
        live.stop();
        log.replaceWithText("PASS: revoke keeps the musician phase job, a full queue refuses without dropping the oldest, and replacing the project cancels old jobs.");
        return 0;
    } catch (const std::exception& error) {
        log.replaceWithText("FAIL: " + juce::String(error.what()));
        std::cerr << "Phase jobs verification: " << error.what() << '\n';
        return 1;
    }
}

int Workspace::verify_phase_followup(const juce::File& folder) {
    const auto log = folder.getChildFile("phase-followup.txt");
    try {
        if (!folder.isDirectory()) folder.createDirectory();
        need(folder.isDirectory(), "Missing phase follow-up verification directory");
        setSize(1280, 800);
        const FixtureAudio audio;
        state.replace(accented_project(8, audio));
        state.selection.track = {1};
        show_phase();
        need(phase_panel != nullptr, "Phase panel did not open");
        phase_panel->refreshNow();
        phase_panel->quickMicrophonesForTest();
        need(phase_panel->selectedTrackCount() == 8, "The parent's eight microphones were not chosen");
        need(phase_panel->referenceTextForTest().toStdString() ==
                 utf8(u8"Batteria – Città / Rullante «Alto»"),
             "Accented track names were not shown as UTF-8");
        phase_panel->useBarsForTest(1, 1, 1, 2, 1, 1);
        need(phase_panel->rangeTextForTest() == "1.1.1 .. 2.1.1", "Bars and beats were not shown in the range fields");

        const auto wait_for_result = [&](auto&& revision) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (std::chrono::steady_clock::now() < deadline) {
                live.tick();
                phase_panel->refreshNow();
                if (!phase_panel->runningForTest() && phase_panel->result() &&
                    phase_panel->result()->revision == revision)
                    return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return false;
        };

        phase_panel->selectPair({2}, {3});
        const auto first_revision = state.view.revision;
        need(phase_panel->startAnalysisForTest(), "Could not start the follow-up phase analysis");
        need(wait_for_result(first_revision), "The follow-up phase analysis did not finish");
        const auto* result = phase_panel->result();
        need(result && result->tracks.size() == 8 && result->pairs.size() == 28, "Unexpected track or pair count");
        const auto bar_two = MeterIndex(state.view.project->meters).tick(2, 1, 0);
        need(result->range.start == Tick{0} && result->range.end == bar_two,
             "The bars and beats range did not reach the analysis");
        need(phase_panel->curveModeForTest() == "detailed", "The requested curve was not shown for the selected pair");
        phase_panel->selectPair({2}, {4});
        phase_panel->refreshNow();
        need(phase_panel->curveModeForTest() == "summary", "Summary band levels were not shown without a full curve");

        // Preview of the inverted pair changes only the candidate project and leaves the open project alone.
        need(static_cast<bool>(phase_panel->audition), "The Preview button is not connected to transport audition");
        std::shared_ptr<const Project> captured;
        TickRange captured_range{};
        bool auditioned = false;
        phase_panel->audition = [&](std::shared_ptr<const Project> candidate, TickRange range) {
            captured = std::move(candidate);
            captured_range = range;
            auditioned = true;
            return true;
        };
        const auto project_before_preview = *state.view.project;
        const auto revision_before_preview = state.view.revision;
        phase_panel->pressPreviewForTest();
        need(auditioned && captured, "Preview did not play the polarity suggestion");
        need(captured_range.start == Tick{0} && captured_range.end > Tick{0}, "Preview lost the analyzed range");
        const auto inverted_track = std::ranges::find(captured->tracks, TrackId{4}, &Track::id);
        need(inverted_track != captured->tracks.end() && !inverted_track->mix.inverted,
             "The polarity preview candidate did not invert the suggested track");
        need(*state.view.project == project_before_preview && state.view.revision == revision_before_preview,
             "Previewing changed the open project or its revision");

        // Align towards the reference, with the lost frames shown before pressing and previewed without committing.
        phase_panel->selectPair({2}, {3});
        phase_panel->refreshNow();
        need(phase_panel->alignShiftForTest().first == -48, "Align did not move the later track earlier towards the reference");
        need(phase_panel->alignReadyForTest(), "Align preview was refused for the clear delayed pair");
        const auto report = phase_panel->alignReportForTest();
        need(report && report->lost_start_frames == 48 && report->lost_end_frames == 0,
             "The alignment report did not show the 48 dropped frames before pressing");
        need(report->lost_peak_dbfs <= -40.0 && report->lost_peak_dbfs <= 0.0,
             "The alignment report did not show the quiet lost peak");
        captured.reset();
        auditioned = false;
        phase_panel->pressPreviewForTest();
        need(auditioned && captured, "Preview did not play the alignment suggestion");
        const auto moved = std::ranges::find(captured->tracks, TrackId{3}, &Track::id);
        need(moved != captured->tracks.end() && moved->regions.front().offset == 48 &&
                 moved->regions.front().frames == audio.frames - 48,
             "The alignment preview candidate did not move the source window");
        need(*state.view.project == project_before_preview, "Previewing an alignment changed the project");
        phase_panel->pressAlignForTest();
        phase_panel->refreshNow();
        const auto applied = std::ranges::find(state.view.project->tracks, TrackId{3}, &Track::id);
        need(applied != state.view.project->tracks.end() && applied->regions.front().offset == 48 &&
                 applied->regions.front().frames == audio.frames - 48,
             "Align did not apply the previewed alignment");
        need(phase_panel->stale(), "Align did not mark the result out of date");
        state.history(false);
        phase_panel->refreshNow();
        need(*state.view.project == project_before_preview, "Undo did not restore the project after Align");

        // The reverse reference direction moves the earlier track later.
        need(phase_panel->useReferenceForTest({3}), "Could not choose the later track as reference");
        phase_panel->refreshNow();
        need(phase_panel->alignShiftForTest().first == 48, "Align did not move the earlier track later towards the reference");
        need(phase_panel->alignReadyForTest(), "Align preview was refused in the reverse direction");
        const auto reverse_report = phase_panel->alignReportForTest();
        need(reverse_report && reverse_report->lost_start_frames == 2 && reverse_report->lost_peak_dbfs <= -40.0,
             "The reverse alignment report did not show its quiet two dropped frames");
        phase_panel->pressAlignForTest();
        phase_panel->refreshNow();
        const auto reverse_applied = std::ranges::find(state.view.project->tracks, TrackId{2}, &Track::id);
        need(reverse_applied != state.view.project->tracks.end() && reverse_applied->regions.front().offset == 2 &&
                 reverse_applied->regions.front().frames == audio.frames - 2,
             "Align did not move the earlier track later by the requested frames");
        state.history(false);
        phase_panel->refreshNow();
        need(phase_panel->useReferenceForTest({2}), "Could not restore the original reference");

        // Unclear pairs hide the align suggestion and say why no correction is offered.
        phase_panel->selectPair({2}, {5});
        phase_panel->refreshNow();
        need(!phase_panel->alignOfferedForTest() && !phase_panel->alignReadyForTest(),
             "An unclear pair offered an align suggestion");
        need(phase_panel->alignProblemForTest().empty(), "An unclear pair reported an align problem instead of hiding it");

        // Two measurements needing different shifts refuse the one-click alignment and explain why.
        state.replace(ambiguous_project());
        state.selection.track = {1};
        phase_panel->refreshNow();
        phase_panel->chooseTracks({TrackId{1}, TrackId{2}});
        phase_panel->useBarsForTest(1, 1, 1, 2, 1, 1);
        phase_panel->selectPair({1}, {2});
        const auto ambiguous_revision = state.view.revision;
        need(phase_panel->startAnalysisForTest(), "Could not analyze the ambiguous placements");
        need(wait_for_result(ambiguous_revision), "The ambiguous placement analysis did not finish");
        const auto ambiguous_pair = std::ranges::find_if(phase_panel->result()->pairs, [](const PhasePairResult& pair) {
            return pair.from == TrackId{1} && pair.to == TrackId{2};
        });
        need(ambiguous_pair != phase_panel->result()->pairs.end() && ambiguous_pair->measurements.size() == 2,
             "The ambiguous project did not produce two measurements");
        need(ambiguous_pair->measurements[0].clear && ambiguous_pair->measurements[1].clear,
             "The ambiguous measurements were not clear");
        need(std::abs(ambiguous_pair->measurements[0].heard_delay_frames + 48.0) <= 1.0 &&
                 std::abs(ambiguous_pair->measurements[1].heard_delay_frames + 120.0) <= 1.0,
             "The ambiguous measurements did not report the two different delays");
        phase_panel->refreshNow();
        need(phase_panel->alignOfferedForTest() && !phase_panel->alignReadyForTest(),
             "Ambiguous measurements offered a one-click alignment");
        need(phase_panel->alignProblemForTest().find("different shifts") != std::string::npos,
             "The ambiguous alignment refusal did not name the different shifts");
        const auto ambiguous_before = *state.view.project;
        phase_panel->pressAlignForTest();
        phase_panel->refreshNow();
        need(*state.view.project == ambiguous_before, "A refused ambiguous alignment changed the project");

        // The selected section survives an unrelated edit and still drives the range.
        state.replace(accented_project(8, audio));
        state.selection.track = {1};
        phase_panel->refreshNow();
        phase_panel->chooseTracks({});
        phase_panel->quickMicrophonesForTest();
        need(phase_panel->useSectionForTest(juce::String::fromUTF8(utf8(u8"Ritornello «È»").c_str())),
             "Could not choose the accented section");
        phase_panel->selectPair({2}, {3});
        const auto section_revision = state.view.revision;
        need(phase_panel->startAnalysisForTest(), "Could not analyze the section");
        need(wait_for_result(section_revision), "The section analysis did not finish");
        need(phase_panel->result()->range.start == Tick{480} && phase_panel->result()->range.end == Tick{1440},
             "The section did not set the analyzed tick range");
        state.commit(std::array<Command, 1>{Command{SetTrackGain{TrackId{2}, -200}}}, state.view.revision);
        phase_panel->refreshNow();
        need(phase_panel->selectedSectionForTest() == juce::String::fromUTF8(utf8(u8"Ritornello «È»").c_str()),
             "An edit lost the selected section");
        need(phase_panel->stale(), "The edit did not mark the section result out of date");
        need(phase_panel->startAnalysisForTest(), "Could not analyze the section after the edit");
        need(wait_for_result(state.view.revision), "The section analysis after the edit did not finish");
        need(phase_panel->result()->range.start == Tick{480} && phase_panel->result()->range.end == Tick{1440},
             "The kept section did not set the range after the edit");

        // Screenshots with 2, 8 and 24 microphones, accented names and both themes.
        for (const int mics : {2, 8, 24}) {
            state.replace(accented_project(mics, audio));
            state.selection.track = {1};
            phase_panel->refreshNow();
            phase_panel->chooseTracks({});
            phase_panel->quickMicrophonesForTest();
            need(phase_panel->selectedTrackCount() == mics, "Not all microphones were chosen for the screenshot project");
            phase_panel->useBarsForTest(1, 1, 1, 2, 1, 1);
            phase_panel->selectPair({2}, {3});
            const auto shot_revision = state.view.revision;
            need(phase_panel->startAnalysisForTest(), "Could not run the screenshot analysis");
            need(wait_for_result(shot_revision), "The screenshot analysis did not finish");
            need(phase_panel->result() && phase_panel->result()->tracks.size() == static_cast<std::size_t>(mics) &&
                     phase_panel->result()->pairs.size() == static_cast<std::size_t>(mics * (mics - 1) / 2),
                 "The screenshot analysis did not cover every track and pair");
            phase_panel->selectPair({2}, {3});
            need(phase_panel->gridCellForTest() >= 8, "The pair grid is too small to read at 24 tracks");
            for (const bool dark_theme : {true, false}) {
                dark = dark_theme;
                change_theme();
                const auto file = folder.getChildFile("phase-" + juce::String(mics) + "-" + (dark_theme ? "dark" : "light") + ".png");
                need(save_png(file, phase_panel->createComponentSnapshot(phase_panel->getLocalBounds(), true, 1.0f)),
                     "Could not capture the accented phase panel screenshot");
            }
        }
        dark = true;
        change_theme();
        log.replaceWithText("PASS: accented names, bars and beats, summary curves, alignment in both directions, report before press, preview, ambiguous refusal, section retention and 2/8/24 track screenshots.");
        return 0;
    } catch (const std::exception& error) {
        log.replaceWithText("FAIL: " + juce::String(error.what()));
        std::cerr << "Phase follow-up verification: " << error.what() << '\n';
        return 1;
    }
}

} // namespace kj::ui
