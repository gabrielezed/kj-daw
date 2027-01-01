#pragma once

#include <kj/project.hpp>

#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

// VARIANT-001 (ADR-118): moves what a track or the pattern row plays between the project, where it sounds, and the versions
// of a part.
namespace kj {

class PartEditor {
public:
    // `entity` and `add_source` make objects of the project, which a receipt lists. `hidden` and `source` only take IDs.
    PartEditor(Project& project, std::function<std::uint64_t()> entity, std::function<std::uint64_t()> hidden,
               std::function<SourceId()> source, std::function<SourceId(MidiSource)> add_source,
               std::function<PatternId(PatternId)> copy_pattern);

    // Keeps what plays now under the variant that is active and goes on with a copy, as the new one. It sounds the same.
    void try_variant(const std::vector<TrackId>& tracks, Tick start, Tick end, VariantId variant);
    // False when no part in the range has the variant.
    bool select_variant(const std::vector<TrackId>& tracks, Tick start, Tick end, VariantId variant);

private:
    Track& track(TrackId id);
    MidiSource copy_of(MidiSource source);
    void cut_track(Track& track, Tick at);
    void cut_content(PartContent& content, Tick at);
    void divide(TrackId track, Tick at, bool cut_outside);
    PartContent take_out(const Part& part);
    void put_in(const Part& part, VariantId variant, PartContent content);
    bool played_by(TrackId id, VariantId variant, SourceId source);
    void order();

    Project& project_;
    std::function<std::uint64_t()> entity_, hidden_;
    std::function<SourceId()> source_;
    std::function<SourceId(MidiSource)> add_source_;
    std::function<PatternId(PatternId)> copy_pattern_;
    std::unordered_set<std::uint64_t> taken_; // The notes, clips, items and pattern placements that sound.
};

// The error for an ID that nothing in the audible project has. It names the variant that holds it, if there is one.
[[noreturn]] void refuse_missing(const Project& project, std::uint64_t id, const char* otherwise);

} // namespace kj
