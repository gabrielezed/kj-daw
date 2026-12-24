#pragma once

#include "../components/LampButton.hpp"
#include "SampleListener.hpp"

namespace kj::ui {

// Listens to the played part of a bound source and offers what it hears (ADR-062): notes over the waveform, likely
// keys, tempo, and cuts at phrases, notes or beats. Nothing changes until the musician applies it, through the public
// operations that the provider declares. It knows nothing about the provider.
class SourceAnalysis final : public juce::Component {
public:
    static constexpr int row = 30, height = 2 * row + 4;

    SourceAnalysis(Theme& appearance, const InstrumentProvider& device, std::string_view source, SourceMarkers& waveform)
        : theme(appearance), provider(device), binding(source), view(waveform) {
        listener.changed = [this] {
            if (content) show_analysis(view, listener.heard(), content->metadata().frames);
            refresh();
        };
        listener.report = [this](const juce::String& message) { if (report) report(message); };
        listen.setTitle("Analyze sample");
        listen.onClick = [this] {
            if (listener.busy()) listener.cancel();
            else if (heard()) clear();
            else analyze();
        };
        addAndMakeVisible(listen);
        if (provider.divisions) {
            for (auto* lamp : {&phrases, &notes, &beats}) {
                lamp->setTitle("Cut at " + lamp->getName().toLowerCase());
                lamp->onClick = [this, lamp] { lamp->getToggleState() ? discard() : propose(*lamp); };
                addAndMakeVisible(*lamp);
            }
            apply.setTitle("Apply cuts");
            apply.setTooltip("Replaces the slices with the dashed cuts. Undo restores the old ones");
            apply.onClick = [this] { write(view.shown_divisions()); };
            join.setTitle("Remove all cuts");
            join.setTooltip("Discards the dashed cuts, or joins all slices into one");
            join.onClick = [this] { proposed ? discard() : write({}); };
            addAndMakeVisible(apply);
            addAndMakeVisible(join);
            view.on_divisions = [this](std::vector<double> places) {
                if (places.size() > provider.divisions->maximum) {
                    if (report) report("At most " + juce::String(int(provider.divisions->maximum)) + " cuts fit");
                    refresh();
                } else if (proposed) {
                    proposed = std::move(places);
                    refresh();
                } else {
                    write(places);
                }
            };
        }
        for (const auto& operation : provider.operations) {
            if (!operation.offered) continue;
            auto& entry = *offers.emplace_back(std::make_unique<Offer>(operation));
            for (const auto& argument : operation.arguments) {
                auto& box = *entry.choices.emplace_back(std::make_unique<juce::ComboBox>());
                box.setTitle(juce::String(std::string(argument.label)));
                box.setTooltip(box.getTitle());
                for (const auto& choice : argument.choices)
                    box.addItem(juce::String(std::string(choice.label)), box.getNumItems() + 1);
                box.setSelectedId(1, juce::dontSendNotification);
                addAndMakeVisible(box);
            }
            entry.button.setTitle(entry.button.getButtonText());
            entry.button.setTooltip(juce::String(std::string(operation.description)));
            entry.button.onClick = [this, &entry] {
                DeviceInvocation call{entry.operation.id, {}};
                for (std::size_t i = 0; i < entry.choices.size(); ++i) {
                    const auto& argument = entry.operation.arguments[i];
                    call.arguments.push_back({std::string(argument.id),
                        argument.choices[static_cast<std::size_t>(entry.choices[i]->getSelectedId() - 1)].value});
                }
                perform(entry.operation, std::move(call));
            };
            addAndMakeVisible(entry.button);
        }
    }

    // Shows a committed state. Proposed cuts stay until they are applied, discarded or the source changes.
    void show(std::shared_ptr<const AudioAssetContent> source, const DeviceState& current, SampleContext known = {}) {
        if (source != content || known.grid != context.grid) clear();
        context = std::move(known);
        content = std::move(source);
        state = current;
        refresh();
    }

    void clear() {
        listener.clear();
        discard();
        view.show_notes({});
        view.show_sections({});
    }

    void analyze() {
        if (!content || listener.busy()) return;
        const auto frames = content->metadata().frames;
        const auto [from, to] = view.played();
        listener.analyze(content, {static_cast<std::uint64_t>(from * static_cast<double>(frames)),
                                   std::min(frames, static_cast<std::uint64_t>(std::ceil(to * static_cast<double>(frames))))}, context);
    }

    void paint(juce::Graphics& g) override {
        text(g, readout(), {listen.getRight() + 10, 0, getWidth() - listen.getRight() - 14, row}, theme.colors.ink, 12);
    }

    void resized() override {
        auto top = getLocalBounds().removeFromTop(row).reduced(0, 3);
        listen.setBounds(top.removeFromLeft(92));
        auto bottom = getLocalBounds().withTrimmedTop(row + 2).withHeight(row).reduced(0, 3);
        if (provider.divisions) {
            const auto place = [&](juce::Component& item, int width) {
                item.setBounds(bottom.removeFromLeft(width));
                bottom.removeFromLeft(4);
            };
            place(phrases, 80);
            place(notes, 66);
            place(beats, 66);
            place(apply, 58);
            place(join, 58);
        }
        for (auto offer = offers.rbegin(); offer != offers.rend(); ++offer) {
            (*offer)->button.setBounds(bottom.removeFromRight(86));
            bottom.removeFromRight(4);
            for (auto box = (*offer)->choices.rbegin(); box != (*offer)->choices.rend(); ++box) {
                (*box)->setBounds(bottom.removeFromRight(72));
                bottom.removeFromRight(4);
            }
        }
    }

    std::function<void(std::vector<DeviceInvocation>)> invoke;
    std::function<void(const juce::String&)> report;

private:
    struct Offer {
        explicit Offer(const DeviceOperation& declared) : operation(declared), button(juce::String(std::string(declared.label))) {}
        const DeviceOperation& operation;
        std::vector<std::unique_ptr<juce::ComboBox>> choices;
        juce::TextButton button;
    };

    Theme& theme;
    const InstrumentProvider& provider;
    std::string_view binding; // Of the provider, which outlives the editor.
    SourceMarkers& view;
    LampButton listen{theme, "ANALYZE", "Finds the notes, likely keys, phrases and tempo of the played part. Click again to hide them"};
    LampButton phrases{theme, "PHRASES", "Proposes a cut at each phrase, after a pause"};
    LampButton notes{theme, "NOTES", "Proposes a cut at each note or attack"};
    LampButton beats{theme, "BEATS", "Proposes a cut at each beat of the likely tempo"};
    juce::TextButton apply{"Apply"}, join{"Clear"};
    std::vector<std::unique_ptr<Offer>> offers;
    std::shared_ptr<const AudioAssetContent> content;
    SampleContext context;
    DeviceState state;
    std::optional<std::vector<double>> proposed;
    SampleListener listener; // Last, so it stops before anything it refers to.

    const std::optional<SampleAnalysis>& heard() const noexcept { return listener.heard(); }

    // An operation that reads the audio runs once on the worker first. The provider remembers what it heard, so the
    // commit on this thread does not wait for the analysis. An error shows when the commit repeats it.
    void perform(const DeviceOperation& operation, DeviceInvocation call) {
        if (listener.busy()) return;
        if (!operation.reads_audio || !content) {
            if (invoke) invoke({std::move(call)});
            return;
        }
        listener.run([&operation, source = content, device = state, arguments = call.arguments, id = binding](std::stop_token) {
            const auto& media = source->metadata();
            const std::array audio{ResolvedAudioAsset{id, media.rate, media.channels, source->samples(), source}};
            try {
                (void)operation.mutate({device, audio, arguments});
            } catch (const Error&) {
            }
        }, [this, call](const juce::String&) { if (invoke) invoke({call}); });
    }

    double place(std::uint64_t frame) const { return static_cast<double>(frame) / static_cast<double>(content->metadata().frames); }

    void propose(LampButton& lamp) {
        if (!heard()) return;
        const auto most = provider.divisions->maximum;
        std::vector<double> places;
        if (&lamp == &beats) {
            if (!heard()->grid && heard()->tempos.empty()) return;
            // A confirmed tempo needs no guess. Its first beat may lie before or after the played part.
            const auto& grid = heard()->grid;
            const auto beat = 60.0 * heard()->rate / (grid ? grid->bpm : heard()->tempos.front().bpm);
            const auto end = static_cast<double>(heard()->frames.end);
            auto from = static_cast<double>(grid ? grid->first_beat : heard()->tempos.front().first_beat);
            if (grid) from += std::ceil((static_cast<double>(heard()->frames.start) - from) / beat) * beat;
            if (from >= end) return;
            const auto count = static_cast<std::size_t>((end - from) / beat) + 1;
            std::size_t step = 1; // A long sample is cut at every second, fourth or eighth beat.
            while (count / step > most) step *= 2;
            for (std::size_t i = 0; i < count; i += step) {
                const auto at = from + beat * static_cast<double>(i);
                if (at > static_cast<double>(heard()->frames.start) + beat / 8 && at < end - beat / 8)
                    places.push_back(at / static_cast<double>(content->metadata().frames));
            }
        } else {
            auto cuts = heard()->cuts.cuts;
            if (&lamp == &phrases) std::erase_if(cuts, [](const auto& cut) { return cut.kind != SampleCutKind::phrase; });
            // Phrase cuts are the strongest, so the weakest note cuts go first when there are too many.
            std::ranges::stable_sort(cuts, std::ranges::greater{}, &SampleCut::strength);
            if (cuts.size() > most) cuts.resize(most);
            for (const auto& cut : cuts) places.push_back(place(cut.frame));
            std::ranges::sort(places);
        }
        proposed = std::move(places);
        for (auto* other : {&phrases, &notes, &beats}) other->setToggleState(other == &lamp, juce::dontSendNotification);
        refresh();
    }

    void discard() {
        proposed.reset();
        for (auto* lamp : {&phrases, &notes, &beats}) lamp->setToggleState(false, juce::dontSendNotification);
        refresh();
    }

    void write(std::vector<double> places) {
        discard();
        if (invoke) invoke(provider.divisions->write(state, places));
    }

    void refresh() {
        const auto has = [&](SampleCutKind kind) {
            return heard() && std::ranges::any_of(heard()->cuts.cuts, [&](const auto& cut) { return cut.kind == kind; });
        };
        listen.setEnabled(content != nullptr);
        listen.setName(listener.busy() ? "CANCEL" : "ANALYZE");
        listen.setToggleState(heard().has_value(), juce::dontSendNotification);
        phrases.setEnabled(has(SampleCutKind::phrase));
        notes.setEnabled(has(SampleCutKind::note));
        beats.setEnabled(heard() && (heard()->grid || !heard()->tempos.empty()));
        std::vector<double> applied;
        if (provider.divisions && content && !state.type.empty()) applied = provider.divisions->read(state);
        apply.setEnabled(proposed && !proposed->empty());
        join.setEnabled(proposed || !applied.empty());
        view.show_divisions(proposed ? *proposed : std::move(applied), proposed.has_value());
        for (auto& offer : offers) offer->button.setEnabled(content != nullptr && !listener.busy());
        repaint();
    }

    juce::String readout() const {
        if (listener.busy()) return "Listening to the sample...";
        if (proposed) return juce::String(int(proposed->size())) + " cuts proposed. Drag to move, Alt+click to add, double-click to remove, then Apply";
        if (!heard()) return content ? "Find the notes, key, phrases and tempo of this sample" : juce::String();
        return describe_analysis(*heard());
    }
};

} // namespace kj::ui
