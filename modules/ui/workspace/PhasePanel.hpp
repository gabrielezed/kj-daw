#pragma once

#include "../components/LampButton.hpp"
#include "../core/WorkspaceState.hpp"

#include <kj/audio_jobs.hpp>
#include <kj/phase.hpp>
#include <kj/playback.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace kj::ui {

// MIX-013 (ADR-153): phase analysis of multi-microphone tracks and the two corrections that existing operations offer.
// The same measurement functions, job and JSON are used by the panel, the live gateway, MCP and kj-headless.
class PhasePanel final : public juce::Component, private juce::ListBoxModel, private juce::Timer {
public:
    PhasePanel(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Phase");
        setWantsKeyboardFocus(true);
        tracks.setModel(this);
        tracks.setTitle("Tracks");
        tracks.setRowHeight(22);
        tracks.setMultipleSelectionEnabled(true);
        reference.setTitle("Reference");
        reference.setTextWhenNothingSelected("Reference");
        reference.onChange = [this] { repaint(); };
        range.setTitle("Range");
        for (const auto* item : {"Whole song", "Ticks", "Sections"}) range.addItem(item, range.getNumItems() + 1);
        range.setSelectedId(1, juce::dontSendNotification);
        range.onChange = [this] { rangeChanged(); };
        startTick.setTitle("First tick");
        startTick.setTextToShowWhenEmpty("0", theme.colors.muted);
        endTick.setTitle("Last tick");
        endTick.setTextToShowWhenEmpty("3840", theme.colors.muted);
        startTick.onReturnKey = endTick.onReturnKey = [this] { repaint(); };
        mics.setTooltip("Choose the microphones below the selected track or its parent");
        mics.onClick = [this] { chooseParentMicrophones(); };
        analyze.setTooltip("Run the phase job for the chosen tracks, reference and range");
        analyze.onClick = [this] { startAnalysis(); };
        cancelButton.setTooltip("Stop the running phase job");
        cancelButton.onClick = [this] { cancelAnalysis(); };
        invert.setTooltip("Turn one track over through tracks.set-polarity, only when you press this");
        invert.onClick = [this] { invertPolarity(); };
        save.setTooltip("Save delay and polarity to an existing relation through relations.measure, only when you press this");
        save.onClick = [this] { saveToRelations(); };
        align.setTooltip("Align the other track to the reference with frame precision through tracks.align-phase, only when you press this");
        align.onClick = [this] { alignTime(); };
        for (auto* child : std::array<juce::Component*, 12>{&tracks, &reference, &range, &startTick, &endTick, &mics,
                                                           &analyze, &cancelButton, &invert, &save, &align, &sections})
            addAndMakeVisible(child);
        sections.setTitle("Section");
        sections.setTextWhenNothingSelected("Choose a section");
        sections.onChange = [this] { repaint(); };
        setSize(980, 660);
        loadTracks();
        rangeChanged();
        startTimerHz(8);
    }
    ~PhasePanel() override { tracks.setModel(nullptr); }

    // Filled by Workspace when the window opens.
    std::function<std::string(std::shared_ptr<const Project>, PhaseRequest, std::string)> start;
    std::function<AudioJobInfo(const std::string&)> status;
    std::function<void(const std::string&)> cancel;
    std::function<void(std::span<const Command>, Revision)> apply;
    std::function<void(const juce::String&)> report;

    // Test hooks.
    void chooseTracks(const std::vector<TrackId>& ids) {
        chosen.clear();
        for (const auto id : ids) chosen.insert(id.value);
        syncListSelection();
        syncReference();
        repaint();
    }
    void selectPair(TrackId from, TrackId to) {
        pairFrom = from.value;
        pairTo = to.value;
        enable();
        repaint();
    }
    const PhaseResult* result() const {
        return state.shared_phase && state.shared_phase->result ? state.shared_phase->result.get() : nullptr;
    }
    bool stale() const { return state.shared_phase && state.shared_phase->stale(*state.view.project); }
    std::string job() const { return jobId; }
    double progress() const { return static_cast<double>(progressPermille) / 1000.0; }
    std::pair<std::uint64_t, std::uint64_t> selectedPair() const { return {pairFrom, pairTo}; }
    int selectedTrackCount() const { return static_cast<int>(chosen.size()); }
    bool startAnalysisForTest() { startAnalysis(); return !jobId.empty(); }
    void refreshNow() { poll(); }
    void quickMicrophonesForTest() { chooseParentMicrophones(); }
    void pressInvertForTest() { invertPolarity(); }
    void pressSaveForTest() { saveToRelations(); }
    void pressAlignForTest() { alignTime(); }
    bool pressKeyForTest(int keyCode) { return keyPressed(juce::KeyPress(keyCode)); }
    int gridCellForTest() const {
        const auto ids = gridTracks();
        if (!result() || ids.size() < 2) return 0;
        return std::max(4, std::min(gridArea.getWidth(), gridArea.getHeight()) / (static_cast<int>(ids.size()) + 1));
    }
    void cancelForTest() { cancelAnalysis(); }
    bool runningForTest() const { return jobRunning; }
    void useTicksForTest(Tick first, Tick last) {
        range.setSelectedId(2, juce::dontSendNotification);
        startTick.setText(std::to_string(first.value), false);
        endTick.setText(std::to_string(last.value), false);
        rangeChanged();
    }

private:
    struct TrackRow {
        TrackId id;
        juce::String path;
        TrackRole role{};
        TrackId parent{};
    };
    WorkspaceState& state;
    Theme& theme;
    bool loading{};
    std::vector<TrackRow> rows;
    std::set<std::uint64_t> chosen;
    juce::ListBox tracks;
    juce::ComboBox reference, range, sections;
    juce::TextEditor startTick, endTick;
    juce::TextButton mics{"Parent's mics"}, analyze{"Analyze"}, cancelButton{"Cancel"}, invert{"Invert Polarity"},
        save{"Save to Relations"}, align{"Align"};
    std::string jobId;
    unsigned progressPermille{};
    bool jobRunning{};
    juce::String jobMessage;
    std::uint64_t pairFrom{}, pairTo{};
    std::uint64_t generation{};
    std::size_t trackSignature{};
    std::uint64_t revisionSeen{};
    const PhaseResult* lastResult{};
    juce::Rectangle<int> tracksArea, controlsArea, gridArea, valuesArea, curveArea, statusArea, detailRowArea;

    static std::string path_of(const Project& project, TrackId id) {
        std::string path;
        for (std::size_t level = 0; id.value && level < project.tracks.size(); ++level) {
            const auto found = std::ranges::find(project.tracks, id, &Track::id);
            if (found == project.tracks.end()) break;
            path = found->name + (path.empty() ? "" : " / ") + path;
            id = found->parent;
        }
        return path;
    }
    void loadTracks() {
        loading = true;
        const auto& project = *state.view.project;
        rows.clear();
        for (const auto& track : project.tracks) {
            rows.push_back({track.id, juce::String::fromUTF8(path_of(project, track.id).c_str()), track.role, track.parent});
        }
        tracks.updateContent();
        syncListSelection();
        reference.clear(juce::dontSendNotification);
        for (std::size_t i = 0; i < rows.size(); ++i) reference.addItem(rows[i].path, static_cast<int>(i + 1));
        syncReference();
        sections.clear(juce::dontSendNotification);
        for (std::size_t i = 0; i < project.markers.size(); ++i) {
            const auto& marker = project.markers[i];
            if (marker.length.value <= 0) continue;
            sections.addItem(juce::String::fromUTF8(marker.name.c_str()), static_cast<int>(i + 1));
        }
        trackSignature = rows.size();
        generation = state.generation;
        loading = false;
    }
    void syncListSelection() {
        const bool was = loading;
        loading = true;
        tracks.deselectAllRows();
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (chosen.contains(rows[i].id.value)) tracks.selectRow(static_cast<int>(i), true, false);
        loading = was;
    }
    void syncReference() {
        std::uint64_t preferred = 0;
        if (reference.getSelectedId() > 0 && static_cast<std::size_t>(reference.getSelectedId()) <= rows.size())
            preferred = rows[static_cast<std::size_t>(reference.getSelectedId() - 1)].id.value;
        int select = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].id.value == preferred && chosen.contains(preferred)) select = static_cast<int>(i + 1);
        if (!select)
            for (std::size_t i = 0; i < rows.size(); ++i)
                if (chosen.contains(rows[i].id.value)) { select = static_cast<int>(i + 1); break; }
        if (select != reference.getSelectedId()) reference.setSelectedId(select, juce::dontSendNotification);
    }
    void rangeChanged() {
        const int id = range.getSelectedId();
        startTick.setVisible(id == 2);
        endTick.setVisible(id == 2);
        sections.setVisible(id == 3);
        repaint();
    }
    void chooseParentMicrophones() {
        const auto& project = *state.view.project;
        TrackId anchor = state.selection.track;
        if (!chosen.empty()) {
            const auto found = std::ranges::find(project.tracks, TrackId{*chosen.begin()}, &Track::id);
            if (found != project.tracks.end()) anchor = found->id;
        }
        TrackId parent = anchor;
        const auto own = std::ranges::find(project.tracks, anchor, &Track::id);
        if (own != project.tracks.end() && own->role != TrackRole::instrument && own->role != TrackRole::take && own->parent.value)
            parent = own->parent;
        std::vector<TrackId> picks;
        for (const auto& track : project.tracks)
            if (track.role == TrackRole::microphone && track.parent == parent) picks.push_back(track.id);
        if (picks.empty()) {
            if (report) report("No microphones below that track");
            return;
        }
        chooseTracks(picks);
        if (report) report(static_cast<int>(picks.size()) == 1 ? "Chose the microphone below the parent" : "Chose the parent's microphones");
    }
    void startAnalysis() {
        if (!start) return;
        if (chosen.empty()) {
            if (report) report("Choose at least one track");
            return;
        }
        const auto& project = *state.view.project;
        PhaseRequest request;
        for (const auto& track : project.tracks)
            if (chosen.contains(track.id.value)) request.tracks.push_back(track.id);
        if (!chosen.contains(reference.getSelectedId() > 0 && static_cast<std::size_t>(reference.getSelectedId()) <= rows.size()
                                 ? rows[static_cast<std::size_t>(reference.getSelectedId() - 1)].id.value
                                 : 0))
            request.reference = request.tracks.front();
        else request.reference = rows[static_cast<std::size_t>(reference.getSelectedId() - 1)].id;
        try {
            switch (range.getSelectedId()) {
                case 1: {
                    const auto extent = playback_extent(project);
                    if (extent.value <= 0) throw Error(ErrorCode::invalid, "The project has no audio or music to analyze");
                    request.range = {Tick{0}, extent};
                    break;
                }
                case 2:
                    request.range = {Tick{std::stoll(startTick.getText().toStdString())}, Tick{std::stoll(endTick.getText().toStdString())}};
                    break;
                case 3: {
                    const auto id = static_cast<std::size_t>(sections.getSelectedId());
                    if (!id || id > project.markers.size()) throw Error(ErrorCode::invalid, "Choose a section");
                    const auto& marker = project.markers[id - 1];
                    request.range = {marker.start, Tick{marker.start.value + marker.length.value}};
                    break;
                }
                default: throw Error(ErrorCode::invalid, "Choose a range");
            }
            if (pairFrom && pairTo && chosen.contains(pairFrom) && chosen.contains(pairTo))
                request.curves.emplace_back(TrackId{pairFrom}, TrackId{pairTo});
            request.revision = state.view.revision;
            validate_phase_request(project, request);
            jobMessage.clear();
            jobId = start(state.view.project, std::move(request), "You");
            jobRunning = !jobId.empty();
            progressPermille = 0;
            if (report) report("Phase analysis started");
        } catch (const std::exception& error) {
            if (report) report(juce::String::fromUTF8(error.what()));
        }
        enable();
        repaint();
    }
    void cancelAnalysis() {
        if (!jobRunning || jobId.empty()) return;
        try {
            if (cancel) cancel(jobId);
            if (report) report("Cancelling phase analysis");
        } catch (const std::exception& error) {
            if (report) report(juce::String::fromUTF8(error.what()));
        }
    }
    const PhasePairResult* currentPair() const {
        const auto* found = result();
        if (!found || (!pairFrom && !pairTo)) return nullptr;
        for (const auto& pair : found->pairs)
            if ((pair.from.value == pairFrom && pair.to.value == pairTo) || (pair.from.value == pairTo && pair.to.value == pairFrom))
                return &pair;
        return nullptr;
    }
    const PhaseMeasurement* chosenMeasurement() const {
        const auto* pair = currentPair();
        if (!pair) return nullptr;
        const PhaseMeasurement* best = nullptr;
        for (const auto& measurement : pair->measurements) {
            if (measurement.clear) {
                const auto value = phase_worst_level_db(measurement);
                if (!best || (value && phase_worst_level_db(*best) && *value < *phase_worst_level_db(*best))) best = &measurement;
            } else if (!best) best = &measurement;
        }
        return best;
    }
    bool currentClear() const {
        const auto* pair = currentPair();
        return pair && phase_pair_worst_level_db(*pair).has_value() && !stale();
    }
    void enable() {
        cancelButton.setEnabled(jobRunning);
        analyze.setEnabled(!jobRunning && !chosen.empty());
        const auto* measurement = chosenMeasurement();
        const bool usable = currentClear() && measurement && measurement->clear;
        invert.setEnabled(usable && measurement->heard_inverted);
        save.setEnabled(usable);
        align.setEnabled(usable && std::llround(measurement->heard_delay_frames) != 0);
        mics.setEnabled(!rows.empty());
        rangeChanged();
    }
    void invertPolarity() {
        const auto* pair = currentPair();
        const auto* measurement = chosenMeasurement();
        if (!pair || !measurement || !measurement->clear || !measurement->heard_inverted || stale() || !apply) return;
        auto target = pair->to;
        if (target.value == referenceSelectedId()) target = pair->from;
        const auto found = std::ranges::find(state.view.project->tracks, target, &Track::id);
        if (found == state.view.project->tracks.end()) return;
        try {
            apply(std::array<Command, 1>{Command{SetTrackPolarity{target, !found->mix.inverted}}}, state.view.revision);
            if (report) report("Polarity inverted on " + juce::String(found->name));
        } catch (const std::exception& error) {
            if (report) report(juce::String::fromUTF8(error.what()));
        }
        enable();
        repaint();
    }
    std::uint64_t referenceSelectedId() const {
        const int id = reference.getSelectedId();
        return id > 0 && static_cast<std::size_t>(id) <= rows.size() ? rows[static_cast<std::size_t>(id - 1)].id.value : 0;
    }
    void alignTime() {
        const auto* pair = currentPair();
        const auto* found = result();
        const auto* measurement = chosenMeasurement();
        if (!pair || !found || !measurement || !measurement->clear || stale() || !apply) return;
        const auto wanted = -static_cast<int>(std::llround(measurement->heard_delay_frames));
        if (!wanted) return;
        auto move = pair->to, refTrack = pair->from;
        if (move.value == referenceSelectedId()) {
            move = pair->from;
            refTrack = pair->to;
        }
        const auto before = state.view.revision;
        try {
            apply(std::array<Command, 1>{Command{AlignTrackPhase{move, refTrack, found->analysed_range.start,
                found->analysed_range.end, wanted}}}, before);
            if (state.view.revision != before && report)
                report("Aligned by " + juce::String(wanted) + " frames; analyze again to check");
        } catch (const std::exception& error) {
            if (report) report(juce::String::fromUTF8(error.what()));
        }
        enable();
        repaint();
    }
    void saveToRelations() {
        const auto* pair = currentPair();
        const auto* measurement = chosenMeasurement();
        if (!pair || !measurement || !measurement->clear || stale() || !apply) return;
        const auto& project = *state.view.project;
        const Relation* existing = nullptr;
        for (const auto& relation : project.relations) {
            if (!measurable(relation.kind)) continue;
            if ((relation.from == pair->from && relation.to == pair->to) || (relation.from == pair->to && relation.to == pair->from)) {
                existing = &relation;
                break;
            }
        }
        try {
            if (existing) {
                if (existing->state == RelationState::rejected) {
                    if (report) report("That relation was rejected. Remove or restore it in Roles and Relations first");
                    return;
                }
                apply(std::array<Command, 1>{Command{MeasureRelation{existing->id}}}, state.view.revision);
            } else {
                const AddRelation add{RelationKind::same_source, pair->from, pair->to, RelationState::confirmed, RelationAuthor::musician, {}};
                const auto preview = state.preview(std::array<Command, 1>{Command{add}}, state.view.revision,
                                                   std::numeric_limits<std::size_t>::max());
                if (preview.created.empty()) throw Error(ErrorCode::invalid, "Could not add the relation");
                const std::array<Command, 2> commands{Command{add}, Command{MeasureRelation{RelationId{preview.created.front()}}}};
                apply(commands, state.view.revision);
            }
            if (report) report("Saved delay and polarity to Roles and Relations");
        } catch (const std::exception& error) {
            if (report) report(juce::String::fromUTF8(error.what()));
        }
        enable();
        repaint();
    }
    void poll() {
        if (generation != state.generation) {
            loadTracks();
            jobId.clear();
            jobRunning = false;
            progressPermille = 0;
            pairFrom = pairTo = 0;
            jobMessage.clear();
            lastResult = nullptr;
        }
        if (revisionSeen != state.view.revision || generation != state.generation) {
            revisionSeen = state.view.revision;
            loadTracks();
        }
        if (jobId.size() && status) {
            try {
                const auto info = status(jobId);
                progressPermille = info.progress_permille;
                if (info.state == AudioJobState::completed) {
                    jobRunning = false;
                    jobId.clear();
                    jobMessage = "Completed";
                } else if (info.state == AudioJobState::cancelled) {
                    jobRunning = false;
                    jobId.clear();
                    jobMessage = "Cancelled";
                } else if (info.state == AudioJobState::failed) {
                    jobRunning = false;
                    jobId.clear();
                    jobMessage = juce::String::fromUTF8(info.error_message.c_str());
                } else if (info.state == AudioJobState::expired) {
                    jobRunning = false;
                    jobId.clear();
                    jobMessage = "Expired";
                }
            } catch (const std::exception&) {
                jobRunning = false;
                jobId.clear();
            }
        }
        const auto* current = result();
        if (current != lastResult) {
            lastResult = current;
            if (current) {
                bool pair_exists = false;
                for (const auto& pair : current->pairs)
                    if ((pair.from.value == pairFrom && pair.to.value == pairTo) ||
                        (pair.from.value == pairTo && pair.to.value == pairFrom)) pair_exists = true;
                if (!pair_exists && !current->pairs.empty()) {
                    pairFrom = current->pairs.front().from.value;
                    pairTo = current->pairs.front().to.value;
                }
            }
            enable();
        }
        repaint();
    }
    void timerCallback() override { poll(); enable(); }
    int getNumRows() override { return static_cast<int>(rows.size()); }
    void selectedRowsChanged(int) override {
        if (loading) return;
        chosen.clear();
        for (int row = 0; row < tracks.getNumSelectedRows(); ++row) {
            const auto index = tracks.getSelectedRow(row);
            if (index >= 0 && static_cast<std::size_t>(index) < rows.size())
                chosen.insert(rows[static_cast<std::size_t>(index)].id.value);
        }
        syncReference();
        enable();
        repaint();
    }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool) override {
        if (row < 0 || static_cast<std::size_t>(row) >= rows.size()) return;
        const auto& item = rows[static_cast<std::size_t>(row)];
        const bool on = chosen.contains(item.id.value);
        g.fillAll(row % 2 ? theme.colors.alternate : theme.colors.well);
        const auto box = juce::Rectangle<float>(12.0f, 4.0f, 14.0f, 14.0f).withY(static_cast<float>(height) / 2 - 7.0f);
        g.setColour(on ? theme.colors.accent : theme.colors.line);
        on ? g.fillRoundedRectangle(box, 2.0f) : g.drawRoundedRectangle(box, 2.0f, 1.0f);
        if (on) {
            g.setColour(theme.colors.well);
            g.drawLine(box.getX() + 3, box.getCentreY(), box.getCentreX() - 1, box.getBottom() - 4, 2.0f);
            g.drawLine(box.getCentreX() - 1, box.getBottom() - 4, box.getRight() - 3, box.getY() + 4, 2.0f);
        }
        text(g, item.path, {32, 2, width - 38, height - 4}, theme.colors.ink, 12);
    }
    void mouseDown(const juce::MouseEvent& event) override {
        const auto point = event.getPosition();
        if (!gridArea.contains(point) || !result()) return;
        const auto* found = result();
        const auto trackIds = gridTracks();
        if (trackIds.size() < 2) return;
        const int n = static_cast<int>(trackIds.size());
        const auto cell = std::max(4, std::min(gridArea.getWidth(), gridArea.getHeight()) / (n + 1));
        const auto x = (point.x - gridArea.getX()) / cell - 1;
        const auto y = (point.y - gridArea.getY()) / cell - 1;
        if (x < 0 || y < 0 || x >= n || y >= n || x == y) return;
        const auto first = trackIds[static_cast<std::size_t>(x)], second = trackIds[static_cast<std::size_t>(y)];
        const auto matched = std::ranges::any_of(found->pairs, [&](const PhasePairResult& pair) {
            return (pair.from == first && pair.to == second) || (pair.from == second && pair.to == first);
        });
        if (!matched) return;
        pairFrom = first.value;
        pairTo = second.value;
        enable();
        repaint();
    }
    bool keyPressed(const juce::KeyPress& key) override {
        const auto* found = result();
        if (!found || found->pairs.empty()) return false;
        const auto code = key.getKeyCode();
        if (code != juce::KeyPress::leftKey && code != juce::KeyPress::rightKey && code != juce::KeyPress::upKey &&
            code != juce::KeyPress::downKey)
            return false;
        int current = -1;
        for (std::size_t i = 0; i < found->pairs.size(); ++i) {
            const auto& pair = found->pairs[i];
            if ((pair.from.value == pairFrom && pair.to.value == pairTo) || (pair.from.value == pairTo && pair.to.value == pairFrom))
                current = static_cast<int>(i);
        }
        const int next = (current < 0 ? 0 : current + (code == juce::KeyPress::rightKey || code == juce::KeyPress::downKey ? 1 : -1));
        if (next < 0 || next >= static_cast<int>(found->pairs.size())) return true;
        pairFrom = found->pairs[static_cast<std::size_t>(next)].from.value;
        pairTo = found->pairs[static_cast<std::size_t>(next)].to.value;
        enable();
        repaint();
        return true;
    }
    std::vector<TrackId> gridTracks() const {
        const auto* found = result();
        std::vector<TrackId> ids;
        if (!found) return ids;
        for (const auto& track : found->tracks) ids.push_back(track.id);
        return ids;
    }
    void resized() override {
        auto area = getLocalBounds().reduced(12, 8);
        detailRowArea = area.removeFromTop(24);
        area.removeFromTop(4);
        auto top = area.removeFromTop(168);
        tracksArea = top.removeFromLeft(280);
        top.removeFromLeft(12);
        controlsArea = top;
        tracks.setBounds(tracksArea.withTrimmedTop(18));
        auto controls = controlsArea.withTrimmedTop(16);
        auto line = controls.removeFromTop(26);
        line.removeFromLeft(72);
        reference.setBounds(line.removeFromLeft(220).withTrimmedRight(8));
        mics.setBounds(line.removeFromLeft(130));
        line = controls.removeFromTop(28);
        line.removeFromLeft(72);
        range.setBounds(line.removeFromLeft(120).withTrimmedRight(4));
        sections.setBounds(line.removeFromLeft(180).withTrimmedRight(4));
        startTick.setBounds(line.removeFromLeft(64).withTrimmedRight(4));
        endTick.setBounds(line.removeFromLeft(64));
        line = controls.removeFromTop(30);
        analyze.setBounds(line.removeFromLeft(86).withTrimmedRight(4));
        cancelButton.setBounds(line.removeFromLeft(74));
        area.removeFromTop(8);
        auto bottom = area;
        auto left = bottom.removeFromLeft(300);
        gridArea = left.removeFromTop(std::max(80, std::min(260, left.getHeight() - 112)));
        left.removeFromTop(8);
        auto buttons = left.removeFromTop(26);
        invert.setBounds(buttons.removeFromLeft(130));
        buttons.removeFromLeft(4);
        save.setBounds(buttons.removeFromLeft(130));
        left.removeFromTop(4);
        align.setBounds(left.removeFromTop(26).removeFromLeft(130));
        statusArea = left;
        bottom.removeFromLeft(12);
        valuesArea = bottom.removeFromTop(std::max(70, std::min(118, bottom.getHeight() / 3)));
        bottom.removeFromTop(6);
        curveArea = bottom;
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(theme.colors.panel);
        const auto heading = [&](const juce::String& value, juce::Rectangle<int> area) {
            text(g, value, area, theme.colors.muted, 11, true);
        };
        text(g, "Phase between microphones", detailRowArea, theme.colors.ink, 14, true);
        heading("TRACKS", tracksArea.withHeight(16));
        const auto c = controlsArea.withTrimmedTop(16);
        heading("REFERENCE", {c.getX(), c.getY(), 72, 26});
        heading("RANGE", {c.getX(), c.getY() + 26, 72, 28});
        const auto statusLine = juce::Rectangle<int>(c.getX() + 170, c.getY() + 56, std::max(1, c.getWidth() - 170), 24);
        text(g, jobRunning ? "Running  " + juce::String(static_cast<int>(progress() * 100)) + "%" : jobMessage, statusLine,
             theme.colors.muted, 12);
        if (jobRunning) {
            const auto progressBar = juce::Rectangle<int>(c.getX(), c.getY() + 84,
                std::max(1, c.getWidth() * static_cast<int>(progressPermille) / 1000), 6);
            g.setColour(theme.colors.accent);
            g.fillRoundedRectangle(progressBar.toFloat(), 2.0f);
        }
        auto info = juce::Rectangle<int>(c.getX(), c.getY() + 96, c.getWidth(), 22);
        heading("READS", info.removeFromLeft(72));
        text(g, "Recorded levels, before item/take gain, faders and effects; stereo summed to mono; track polarity as heard", info,
             theme.colors.muted, 11);
        if (state.shared_phase && state.shared_phase->result) {
            auto who = juce::Rectangle<int>(c.getX(), c.getY() + 118, c.getWidth(), 20);
            heading("LATEST", who.removeFromLeft(72));
            const auto& shared = *state.shared_phase;
            text(g, juce::String::fromUTF8(shared.startedBy.c_str()) + "  /  rev " +
                     juce::String(static_cast<juce::int64>(shared.result->revision)) +
                     (stale() ? "  /  OUT OF DATE: an analyzed track or its timing changed" : "  /  current"),
                 who, stale() ? theme.colors.danger : theme.colors.muted, 11, stale());
        }
        paintGrid(g);
        paintDetails(g);
        paintCurve(g);
    }
    void paintOverChildren(juce::Graphics& g) override {
        g.setColour(theme.colors.line);
        g.drawRect(tracks.getBounds());
        g.drawRect(gridArea);
        g.drawRect(valuesArea);
        g.drawRect(curveArea);
    }
    void paintGrid(juce::Graphics& g) {
        const auto* found = result();
        const auto ids = gridTracks();
        const int n = static_cast<int>(ids.size());
        if (!found || n < 2) {
            text(g, found ? "Select tracks and Analyze to see the pair grid." : "No analysis yet. Choose tracks and press Analyze.",
                 gridArea.reduced(8, 6), theme.colors.muted, 12);
            return;
        }
        const int cell = std::max(4, std::min(gridArea.getWidth(), gridArea.getHeight()) / (n + 1));
        const auto origin = gridArea.getTopLeft();
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                const auto rect = juce::Rectangle<int>(origin.x + (j + 1) * cell, origin.y + (i + 1) * cell, cell - 1, cell - 1);
                if (i == j) {
                    g.setColour(theme.colors.grid);
                    g.fillRect(rect);
                    continue;
                }
                const auto first = ids[static_cast<std::size_t>(i)], second = ids[static_cast<std::size_t>(j)];
                const PhasePairResult* pair = nullptr;
                for (const auto& entry : found->pairs)
                    if ((entry.from == first && entry.to == second) || (entry.from == second && entry.to == first)) pair = &entry;
                if (!pair) {
                    g.setColour(theme.colors.well);
                    g.fillRect(rect);
                    continue;
                }
                const auto worst = phase_pair_worst_level_db(*pair);
                bool needs = false;
                for (const auto& measurement : pair->measurements)
                    if (measurement.clear && (measurement.heard_inverted || std::llround(measurement.heard_delay_frames) != 0)) needs = true;
                const bool selected = (pairFrom == first.value && pairTo == second.value) || (pairFrom == second.value && pairTo == first.value);
                if (!worst) {
                    // Not assessable: hatch, no symbol.
                    g.setColour(theme.colors.well);
                    g.fillRect(rect);
                    g.setColour(theme.colors.muted.withAlpha(0.5f));
                    for (int d = -rect.getHeight(); d < rect.getWidth(); d += 5)
                        g.drawLine(static_cast<float>(rect.getX() + d), static_cast<float>(rect.getBottom()),
                                   static_cast<float>(rect.getX() + d + rect.getHeight()), static_cast<float>(rect.getY()), 1.0f);
                } else if (needs) {
                    g.setColour(theme.colors.danger.withAlpha(0.42f));
                    g.fillRect(rect);
                    g.setColour(theme.colors.ink);
                    g.drawLine(juce::Line<float>(static_cast<float>(rect.getX() + 2), static_cast<float>(rect.getY() + 2),
                                                 static_cast<float>(rect.getRight() - 2), static_cast<float>(rect.getBottom() - 2)), 1.5f);
                    g.drawLine(juce::Line<float>(static_cast<float>(rect.getX() + 2), static_cast<float>(rect.getBottom() - 2),
                                                 static_cast<float>(rect.getRight() - 2), static_cast<float>(rect.getY() + 2)), 1.5f);
                } else {
                    g.setColour(theme.colors.accent.withAlpha(0.32f));
                    g.fillRect(rect);
                    g.setColour(theme.colors.muted);
                    g.drawEllipse(rect.toFloat().reduced(static_cast<float>(cell) * 0.28f), 1.2f);
                }
                if (selected) {
                    g.setColour(theme.colors.focus);
                    g.drawRect(rect.expanded(1), 2);
                }
                g.setColour(theme.colors.line);
                g.drawRect(rect);
            }
        }
        g.setColour(theme.colors.line);
        // Numbers stay readable at 24 tracks; names join them when the cells have room.
        const bool compact = cell < 36;
        for (int i = 0; i < n; ++i) {
            const auto id = ids[static_cast<std::size_t>(i)];
            const auto track = std::ranges::find(found->tracks, id, &PhaseTrackResult::id);
            const auto name = track != found->tracks.end() ? juce::String::fromUTF8(track->name.c_str()) : juce::String();
            const auto shortName = name.substring(0, 2);
            g.setColour(theme.colors.muted);
            g.setFont(compact ? 8.0f : 9.0f);
            g.drawText(compact ? juce::String(i + 1) : juce::String(i + 1) + " " + shortName,
                       origin.x + 1, origin.y + (i + 1) * cell, cell, cell - 1,
                       compact ? juce::Justification::centred : juce::Justification::centredLeft, false);
            g.drawText(juce::String(i + 1), origin.x + (i + 1) * cell, origin.y + 1, cell - 1, cell,
                       juce::Justification::centred, false);
        }
    }
    void paintDetails(juce::Graphics& g) {
        const auto* found = result();
        const auto* pair = currentPair();
        const auto* measurement = chosenMeasurement();
        if (!found || !pair) {
            text(g, "Select a cell of the grid (arrows move between pairs).", valuesArea.reduced(6, 4), theme.colors.muted, 12);
            return;
        }
        std::vector<juce::String> lines;
        const auto name = [&](TrackId id) {
            const auto track = std::ranges::find(found->tracks, id, &PhaseTrackResult::id);
            return track != found->tracks.end() ? juce::String::fromUTF8(track->name.c_str()) : juce::String(static_cast<juce::int64>(id.value));
        };
        const auto worst = phase_pair_worst_level_db(*pair);
        bool needs = false;
        for (const auto& item : pair->measurements)
            if (item.clear && (item.heard_inverted || std::llround(item.heard_delay_frames) != 0)) needs = true;
        lines.push_back(name(pair->from) + "  vs  " + name(pair->to) + "   /   " +
                        (!worst ? "not assessable: no clear measurement" : needs ? "needs correction" : "clear") +
                        (worst ? "   /   worst predicted " + juce::String(*worst, 1) + " dB" : ""));
        if (pair->measurements.empty()) {
            lines.push_back("Nothing measurable in this range. See the omissions:");
            for (const auto& omitted : pair->omitted)
                lines.push_back("  " + juce::String(std::string(name_of(omitted.reason)).c_str()) + "  ticks " +
                                juce::String(omitted.start.value) + " to " + juce::String(omitted.end.value));
        } else {
            for (const auto& item : pair->measurements) {
                const auto ms = [](double frames, unsigned rate) { return juce::String(frames * 1000.0 / rate, 3); };
                auto line = juce::String("Asset ") + juce::String(static_cast<juce::int64>(item.from.value)) + "->" +
                            juce::String(static_cast<juce::int64>(item.to.value)) + "  " + juce::String(item.rate) + " Hz  " +
                            (item.clear ? "" : "UNCLEAR  ");
                line << "heard " << ms(item.heard_delay_frames, item.rate) << " ms (" << juce::String(item.heard_delay_frames, 2)
                     << " fr) " << (item.heard_inverted ? "opposite" : "same") << "  recorded " <<
                     juce::String(static_cast<double>(item.recorded_delay_us) / 1000.0, 3) << " ms  strength " <<
                     juce::String(item.strength, 2) << " clarity " << juce::String(item.clarity, 2);
                if (item.stereo_cancels) line << "  (stereo channels cancel: not judged)";
                lines.push_back(line);
            }
            if (stale()) lines.push_back("Out of date: an edit touched an analyzed track or its timing. Press Analyze to run again; it never starts by itself.");
            if (!measurement || !measurement->clear)
                lines.push_back("No correction offered: the measurement is not clear (weak match, low clarity, stereo cancellation or silence).");
            else if (measurement->heard_inverted)
                lines.push_back("Suggested correction: invert polarity on one track. Listen before and after; nothing changes until you press.");
            if (std::llround(measurement->heard_delay_frames) != 0)
                lines.push_back("Suggested correction: align the other track by " +
                                juce::String(static_cast<juce::int64>(std::llround(-measurement->heard_delay_frames))) +
                                " frames. Preview and listen before and after; nothing changes until you press.");
        }
        auto area = valuesArea.reduced(6, 4);
        for (const auto& line : lines) {
            if (area.getHeight() < 14) break;
            text(g, line, area.removeFromTop(15), theme.colors.ink, 11);
        }
        for (const auto& omitted : pair->omitted) {
            if (area.getHeight() < 14) break;
            text(g, "omitted: " + juce::String(std::string(name_of(omitted.reason)).c_str()) + "  ticks " +
                     juce::String(omitted.start.value) + " to " + juce::String(omitted.end.value),
                 area.removeFromTop(14), theme.colors.muted, 10);
        }
    }
    void paintCurve(juce::Graphics& g) {
        const auto* measurement = chosenMeasurement();
        if (!measurement || !measurement->curve_requested || measurement->curve.bands.empty()) {
            text(g, measurement && measurement->clear
                          ? "This pair has no curve yet. Select it and press Analyze to request its curve."
                          : "No assessable curve for this pair.",
                 curveArea.reduced(8, 6), theme.colors.muted, 12);
            return;
        }
        const auto& curve = measurement->curve;
        const auto plot = curveArea.reduced(42, 24).withTrimmedBottom(18).withTrimmedRight(8);
        if (plot.getWidth() < 80 || plot.getHeight() < 50) return;
        const auto dbLow = -60.0, dbHigh = 6.0;
        const auto xOf = [&](double frequency) {
            return static_cast<float>(plot.getX() + std::log10(std::max(20.0, frequency) / 20.0) / 3.0 * plot.getWidth());
        };
        const auto yOf = [&](double db) {
            const auto clamped = std::clamp(db, dbLow, dbHigh);
            return static_cast<float>(plot.getBottom() - (clamped - dbLow) / (dbHigh - dbLow) * plot.getHeight());
        };
        g.setColour(theme.colors.well);
        g.fillRect(plot);
        for (const auto db : {6.0, 0.0, -6.0, -12.0, -24.0, -36.0, -48.0, -60.0}) {
            g.setColour(db == 0.0 ? theme.colors.line : theme.colors.grid);
            g.drawHorizontalLine(static_cast<int>(std::lround(yOf(db))), static_cast<float>(plot.getX()), static_cast<float>(plot.getRight()));
            text(g, juce::String(static_cast<int>(db)), {curveArea.getX(), static_cast<int>(yOf(db)) - 7, 38, 14},
                 theme.colors.muted, 10, false, juce::Justification::centredRight);
        }
        for (const auto frequency : {100.0, 1000.0, 10000.0}) {
            g.setColour(theme.colors.grid);
            g.drawVerticalLine(static_cast<int>(std::lround(xOf(frequency))), static_cast<float>(plot.getY()), static_cast<float>(plot.getBottom()));
            text(g, frequency == 1000.0 ? "1k" : frequency == 10000.0 ? "10k" : "100", {static_cast<int>(xOf(frequency)) - 20,
                 plot.getBottom() + 2, 40, 14}, theme.colors.muted, 10, false, juce::Justification::centred);
        }
        // Non-assessable bands are hatched, not drawn as a problem.
        for (const auto& band : curve.bands) {
            if (band.assessable || band.high <= band.low) continue;
            const auto x0 = xOf(band.low), x1 = xOf(band.high);
            g.setColour(theme.colors.muted.withAlpha(0.25f));
            for (float x = x0 - plot.getHeight(); x < x1; x += 5.0f)
                g.drawLine(std::max(x0, x), static_cast<float>(plot.getBottom() - std::max(0.0f, x - x0)),
                           std::min(x1, x + static_cast<float>(plot.getHeight())), static_cast<float>(plot.getBottom() -
                               std::min(static_cast<float>(plot.getHeight()), x1 - std::max(x0, x))), 1.0f);
        }
        bool haveNow = false, haveCorr = false;
        juce::Point<float> lastNow, lastCorr;
        for (const auto& band : curve.bands) {
            if (!band.assessable) { haveNow = haveCorr = false; continue; }
            const auto center = std::sqrt(band.low * band.high);
            const auto x = xOf(center);
            const auto now = juce::Point<float>(x, yOf(band.now_db));
            const auto corrected = juce::Point<float>(x, yOf(band.corrected_db));
            // Narrow minimum whisker: shows notches that a band mean would hide.
            g.setColour(theme.colors.accent.withAlpha(0.5f));
            g.drawLine(x, yOf(band.now_min_db), x, yOf(band.now_db), 1.0f);
            g.setColour(theme.colors.focus.withAlpha(0.5f));
            g.drawLine(x + 1.0f, yOf(band.corrected_min_db), x + 1.0f, yOf(band.corrected_db), 1.0f);
            if (haveNow) {
                g.setColour(theme.colors.accent);
                g.drawLine(juce::Line<float>(lastNow, now), 1.6f);
            }
            if (haveCorr) {
                g.setColour(theme.colors.focus);
                const float dashes[] = {3.0f, 2.0f};
                g.drawDashedLine(juce::Line<float>(lastCorr, corrected), dashes, 2, 1.5f);
            }
            g.setColour(theme.colors.accent);
            g.fillEllipse(now.x - 2.0f, now.y - 2.0f, 4.0f, 4.0f);
            g.setColour(theme.colors.focus);
            juce::Path marker;
            marker.startNewSubPath(corrected.x, corrected.y - 3.5f);
            marker.lineTo(corrected.x - 3.0f, corrected.y + 2.5f);
            marker.lineTo(corrected.x + 3.0f, corrected.y + 2.5f);
            marker.closeSubPath();
            g.fillPath(marker);
            lastNow = now;
            lastCorr = corrected;
            haveNow = haveCorr = true;
        }
        g.setColour(theme.colors.line);
        g.drawRect(plot);
        // Legend with line styles and words, not only color.
        text(g, "NOW  solid dot", {plot.getRight() - 118, curveArea.getY() + 2, 114, 14}, theme.colors.accent, 10, true);
        text(g, "CORRECTED  dashed triangle", {plot.getRight() - 188, curveArea.getY() + 16, 184, 14}, theme.colors.focus, 10, true);
        text(g, "hatched = not assessable   whiskers = narrow minimum", {plot.getX(), curveArea.getY() + 2, plot.getWidth() - 200, 14},
             theme.colors.muted, 10);
        text(g, "windows " + juce::String(static_cast<juce::int64>(curve.windows)) +
                    (curve.coherence_available ? "" : "  (too few for coherence)"),
             {plot.getX(), curveArea.getBottom() - 14, plot.getWidth(), 14}, theme.colors.muted, 10);
    }
};

} // namespace kj::ui
