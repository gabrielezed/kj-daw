#include "Workspace.hpp"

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
    if (arrangement.time_selection) task->range = {arrangement.time_selection->first, arrangement.time_selection->second};
    else task->range = {{}, std::max(playback_extent(*task->projects[0]), playback_extent(*task->projects[1]))};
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
    if (comparison) compare_bar.show(comparison->task->mixes, comparison->heard, comparison->match, comparison->task->projects[0] != state.view.project);
}

void Workspace::stop_comparing(bool use) {
    if (!comparison) return;
    const auto ended = std::move(*comparison);
    comparison.reset();
    compare_bar.setVisible(false);
    resized();
    try {
        if (use && ended.heard) state.commit(std::span(&ended.task->choice, 1), state.view.revision);
        if (use) report("Now playing  /  " + juce::String::fromUTF8(ended.task->mixes[ended.heard].name.c_str()), false);
    } catch (const std::exception& e) { report(error_text(e)); }
    transport.update(sounding());
}

} // namespace kj::ui
