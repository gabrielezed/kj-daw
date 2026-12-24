#pragma once

#include "SourceMarkers.hpp"
#include "../core/Text.hpp"

#include <kj/sample_analysis.hpp>

#include <ranges>
#include <thread>

namespace kj::ui {

// Analyzes recorded audio away from the message thread (ADR-062). Belongs to one editor and stops with it.
class SampleListener final {
public:
    // `context` holds the confirmed tempo and what the file says about it.
    void analyze(std::shared_ptr<const AudioAssetContent> content, FrameRange range, SampleContext context = {}) {
        auto found = std::make_shared<std::optional<SampleAnalysis>>();
        run([content = std::move(content), range, found, context = std::move(context)](std::stop_token stop) {
            const auto& media = content->metadata();
            *found = analyze_sample({content->samples(), media.rate, media.channels, range}, context, stop);
        }, [this, found](const juce::String& error) {
            result = std::move(*found);
            if (!result && report) report(error);
        });
    }

    // Runs `work` on a worker, then `done` on the message thread with an error text or none.
    void run(std::function<void(std::stop_token)> work, std::function<void(const juce::String&)> done) {
        const auto id = running = ++requests;
        worker = std::jthread([self = juce::WeakReference<SampleListener>(this), work = std::move(work), done = std::move(done),
                               id](std::stop_token stop) {
            juce::String error;
            try {
                work(stop);
            } catch (const AudioCancelled&) {
                return;
            } catch (const std::exception& failure) {
                error = error_text(failure);
            }
            juce::MessageManager::callAsync([self, done, error, id] {
                if (!self || self->running != id) return;
                self->running = 0;
                done(error);
                if (self && self->changed) self->changed();
            });
        });
        if (changed) changed();
    }

    void cancel() {
        worker.request_stop();
        running = 0;
        if (changed) changed();
    }
    // Waits for the work to end, for when what it reads is about to go away.
    void stop() {
        cancel();
        worker = {};
    }
    void clear() {
        result.reset();
        cancel();
    }

    bool busy() const noexcept { return running != 0; }
    const std::optional<SampleAnalysis>& heard() const noexcept { return result; }

    std::function<void()> changed;
    std::function<void(const juce::String&)> report;

private:
    std::optional<SampleAnalysis> result;
    unsigned requests{}, running{};
    std::jthread worker;
    JUCE_DECLARE_WEAK_REFERENCEABLE(SampleListener)
};

// `shift` is the pitch change that the source is played with, in semitones.
inline juce::String played_key(const SampleKey& key, double shift) {
    return sample_key_name(((key.tonic + juce::roundToInt(shift)) % 12 + 12) % 12, key.scale);
}

// Draws the notes, and the key of each stretch when the key changes.
inline void show_analysis(SourceMarkers& view, const std::optional<SampleAnalysis>& heard, std::uint64_t frames, double shift = 0) {
    std::vector<SourceMarkers::Note> notes;
    std::vector<SourceMarkers::Section> sections;
    const auto place = [&](std::uint64_t frame) { return static_cast<double>(frame) / static_cast<double>(frames); };
    if (heard) {
        for (const auto& segment : heard->notes.segments)
            if (segment.kind == SampleSegmentKind::note)
                notes.push_back({place(segment.frames.start), place(segment.frames.end), segment.note + segment.cents / 100 + shift});
        if (heard->keys.sections.size() > 1)
            for (const auto& section : heard->keys.sections)
                sections.push_back({place(section.frames.start), place(section.frames.end),
                    played_key(section.key, shift) + (section.ambiguous ? "?" : "")});
    }
    view.show_notes(std::move(notes));
    view.show_sections(std::move(sections));
}

// One line of estimates. `speed` is how much faster than recorded the source is played.
inline juce::String describe_analysis(const SampleAnalysis& heard, double shift = 0, double speed = 1) {
    juce::StringArray parts;
    const auto& keys = heard.keys;
    const auto name = [&](std::size_t i) {
        return played_key(keys.candidates[i], shift) + " " + juce::String(juce::roundToInt(keys.candidates[i].score));
    };
    if (keys.candidates.empty()) {
        parts.add("No clear key");
    } else if (keys.sections.size() > 1) {
        // One key for the whole would hide the change. The waveform names every stretch.
        juce::StringArray names;
        for (const auto& section : keys.sections | std::views::take(3)) names.add(played_key(section.key, shift) + (section.ambiguous ? "?" : ""));
        parts.add("Key changes: " + names.joinIntoString(", then ") + (keys.sections.size() > 3 ? "..." : ""));
    } else if (keys.ambiguous) {
        parts.add("Uncertain key: " + name(0) + ", " + name(1) + " or " + name(2));
    } else {
        parts.add("Likely " + name(0) + ", then " + name(1));
    }
    if (heard.grid) {
        parts.add(juce::String(heard.grid->bpm * speed, 1) + " BPM, confirmed");
    } else if (heard.pulse) {
        parts.add("tempo moves from " + juce::String(heard.pulse->slowest * speed, 0) + " to " + juce::String(heard.pulse->fastest * speed, 0) + " BPM");
    } else if (heard.tempos.empty()) {
        parts.add("no clear tempo");
    } else {
        const auto& tempo = heard.tempos.front();
        parts.add(juce::String(tempo.bpm * speed, 1) + " BPM (" + juce::String(juce::roundToInt(tempo.confidence)) + "%)" +
                  (tempo.beats ? ", " + juce::String(int(tempo.beats)) + "-beat loop" : juce::String()));
    }
    const auto count = std::ranges::count(heard.notes.segments, SampleSegmentKind::note, &SampleSegment::kind);
    parts.add(heard.notes.texture == SampleTexture::unclear ? juce::String("several sounds at once") : juce::String(int(count)) + " notes");
    return parts.joinIntoString("   |   ");
}

} // namespace kj::ui
