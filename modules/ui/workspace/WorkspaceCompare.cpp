#include "Workspace.hpp"
#include "KeptTime.hpp"

// VARIANT-004 (ADR-129): two versions of the song side by side. Both are rendered first, and the transport plays the renders in
// place of the song. It is a listening state: the project, its revision and its history do not change.
namespace kj::ui {

void Workspace::compare(const Command& choice, const juce::String& now, const juce::String& other) {
    if (export_busy) return report("KJ is still rendering. Compare when it is done");
    if (transport.recording() || pending_midi) return report("Stop recording before comparing");
    if (!synchronize_device(false)) return; // Already reported.
    auto task = std::make_shared<CompareTask>();
    task->projects = {state.view.project, state.preview(std::span(&choice, 1), state.view.revision, max_batch).state.project};
    task->choice = choice;
    task->mixes[0].name = now.toStdString();
    task->mixes[1].name = other.toStdString();
    const auto range = arrangement.time_selection
        ? TickRange{arrangement.time_selection->first, arrangement.time_selection->second}
        : TickRange{{}, std::max(playback_extent(*task->projects[0]), playback_extent(*task->projects[1]))};
    begin_compare(std::move(task), range);
}

void Workspace::begin_compare(std::shared_ptr<CompareTask> task, TickRange range) {
    task->range = range;
    if (task->range.end <= task->range.start) return report("There is nothing to compare yet");
    if (const auto rate = transport.output_rate()) task->rate = rate;
    task->generation = state.generation;
    const auto guard = juce::Component::SafePointer<Workspace>(this);
    export_job = std::jthread([guard, task, devices = state.devices, domain = &transport.domain()] {
        task->run(devices, domain);
        juce::MessageManager::callAsync([guard, task] { if (guard) guard->finish_compare(task); });
    });
    active_compare = std::move(task);
    begin_export_progress("Cancel");
}

void Workspace::keep_audio(VariantId variant) {
    if (export_busy) return report("KJ is still rendering. Keep the audio when it is done");
    if (!synchronize_device(false)) return; // Already reported.
    try {
        ChannelRenderRequest request;
        if (const auto rate = transport.output_rate()) request.sample_rate = rate;
        RenderPlacement placement;
        placement.keep = variant;
        placement.time = static_cast<std::uint64_t>(juce::Time::currentTimeMillis() / 1000);
        run_audio_render(state.view.project, std::move(request), std::move(placement), false);
    } catch (const std::exception& e) { report(error_text(e)); }
}

namespace {
ComparedMix kept_mix(const Project& project, VariantId variant, const juce::String& name) {
    const auto* kept = find_kept_audio(project, variant);
    if (!kept) throw Error(ErrorCode::missing, "This variant keeps no audio");
    const auto& asset = *find_asset(project, kept->asset);
    if (!asset.content) throw Error(ErrorCode::missing, "The kept audio is missing. The Library says which file");
    return {(name + "  " + kept_time(*kept)).toStdString(), asset.content, {}};
}
} // namespace

void Workspace::hear_kept(VariantId variant) {
    if (export_busy) return report("KJ is still rendering. Listen when it is done");
    if (transport.recording() || pending_midi) return report("Stop recording before listening");
    try {
        auto task = std::make_shared<CompareTask>();
        task->mixes[1] = kept_mix(*state.view.project, variant, mixer.sound_name(variant));
        task->projects = {state.view.project, state.view.project};
        task->kept = variant;
        task->generation = state.generation;
        comparison = Comparison{std::move(task), 1, comparison ? comparison->match : true, {}};
        hear_mix(1);
    } catch (const std::exception& e) {
        stop_comparing();
        return report(error_text(e));
    }
    compare_bar.setVisible(true);
    resized();
    report("Playing the kept audio  /  Close goes back to the song", false);
}

void Workspace::compare_kept(VariantId variant) {
    if (export_busy) return report("KJ is still rendering. Compare when it is done");
    if (!synchronize_device(false)) return; // Already reported.
    try {
        auto task = std::make_shared<CompareTask>();
        task->mixes[0].name = "Now";
        task->mixes[1] = kept_mix(*state.view.project, variant, mixer.sound_name(variant));
        task->mixes[1].name = (mixer.sound_name(variant) + " kept").toStdString(); // Beside another lamp there is no room for the date.
        task->projects = {state.view.project, state.view.project};
        task->kept = variant;
        begin_compare(std::move(task), {{}, playback_extent(*state.view.project)});
    } catch (const std::exception& e) { report(error_text(e)); }
}

void Workspace::finish_compare(std::shared_ptr<CompareTask> task) {
    if (active_compare != task) return;
    active_compare.reset();
    end_export_progress();
    if (task->cancelled || task->generation != state.generation) return report("Comparison cancelled", false);
    if (task->error.isNotEmpty()) return report(task->error);
    const auto match = comparison ? comparison->match : true;
    comparison = Comparison{task, 0, match, {}};
    try { hear_mix(1); }
    catch (const std::exception& e) {
        stop_comparing();
        return report(error_text(e));
    }
    const auto at = transport.position();
    if (at < task->range.start || at >= task->range.end) transport.seek(task->range.start);
    compare_bar.setVisible(true);
    resized();
    report("Comparing  /  T changes between the two at the same place", false);
}

void Workspace::hear_mix(std::size_t side) {
    if (!comparison) return;
    stop_original();
    comparison->heard = side;
    comparison->music = listening_project(*comparison->task->projects[0], comparison->task->range.start, comparison->task->mixes, side, comparison->match);
    transport.update(sounding());
    refresh_compare();
}

void Workspace::match_mixes(bool match) {
    if (!comparison) return;
    comparison->match = match;
    hear_mix(comparison->heard);
}

void Workspace::refresh_compare() {
    if (comparison) compare_bar.show(comparison->task->mixes, comparison->heard, comparison->match, comparison->task->projects[0] != state.view.project, comparison->task->choice.has_value());
}

void Workspace::stop_comparing(bool use) {
    if (!comparison) return;
    const auto ended = std::move(*comparison);
    comparison.reset();
    compare_bar.setVisible(false);
    resized();
    try {
        if (use && ended.heard && ended.task->choice) state.commit(std::span(&*ended.task->choice, 1), state.view.revision);
        if (use) report("Now playing  /  " + juce::String::fromUTF8(ended.task->mixes[ended.heard].name.c_str()), false);
    } catch (const std::exception& e) { report(error_text(e)); }
    transport.update(sounding());
}

} // namespace kj::ui
