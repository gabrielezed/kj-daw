#pragma once

#include "occurrences.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>

// ADR-058: pitch bend, controllers and instrument automation, resolved while a schedule is prepared.
namespace kj {

inline constexpr std::size_t max_modulation_cells = 4'194'304; // 64 MiB, about three hours of moving notes at 48 kHz.
inline constexpr unsigned control_volume = 7, control_expression = 11, control_sustain = 64;

// A lane in frames, with `origin` added to its ticks.
inline AutomationCurve resolve_points(const TempoIndex& timing, const std::vector<AutomationPoint>& points, Tick origin = {}) {
    AutomationCurve curve;
    for (const auto& point : points) {
        curve.frames.push_back(timing.frame({origin.value + point.at.value}).value);
        curve.values.push_back(static_cast<float>(point.value));
        if (point.curve) {
            curve.bends.resize(points.size());
            curve.bends[curve.values.size() - 1] = static_cast<std::int8_t>(point.curve);
        }
    }
    return curve;
}

inline const ControlLane* find_control(const MidiSource& source, unsigned control) {
    const auto found = std::ranges::find(source.controls, control, &ControlLane::control);
    return found == source.controls.end() ? nullptr : &*found;
}

// What one track's prepared notes hear besides their own pitch, velocity and length.
class NoteExpression {
public:
    using Prepare = std::function<PreparedInstrument(const DeviceState&)>;

    NoteExpression(const PlaybackPlan& plan, const Track& track, const InstrumentProvider& provider, DeviceState effective,
                   std::size_t& budget, Prepare build)
        : timing_(plan.timing), tail_(std::uint64_t{plan.rate} * provider.post_note_seconds), modulated_(provider.modulation),
          state_(std::move(effective)), used_(budget), build_(std::move(build)) {
        for (const auto& descriptor : provider.parameters)
            if (modulated_ && descriptor.response == ParameterResponse::bend_range) bend_range_ = number(descriptor.id);
        for (const auto& lane : track.automation) {
            const auto id = instrument_parameter(lane);
            const auto found = id.empty() ? provider.parameters.end()
                                          : std::ranges::find(provider.parameters, id, &ParameterDescriptor::id);
            if (found == provider.parameters.end() || !automatable_instrument_parameter(provider, *found)) continue;
            const auto& descriptor = *found;
            Lane item{&descriptor, resolve_points(timing_, lane.points), number(id)};
            for (std::size_t i = 0; i < lane.points.size(); ++i)
                item.curve.values[i] = static_cast<float>(scale_position(descriptor.scale, descriptor.minimum, descriptor.maximum,
                                                                         automation_decode(descriptor, lane.points[i].value)));
            if (!modulated_ || descriptor.response == ParameterResponse::note) {
                latched_.push_back(std::move(item));
                continue;
            }
            // A silent static level would leave nothing to scale, so notes are prepared at the full one.
            if (descriptor.response == ParameterResponse::amplitude) {
                item.still = descriptor.maximum;
                write(state_, descriptor, descriptor.maximum);
            }
            moving_.push_back(std::move(item));
        }
        instrument_ = build_(state_);
    }

    // Moves to the notes of one placed source.
    void enter(const MidiSource& source, Tick start) {
        source_ = &source;
        start_ = start;
        own_.clear();
        sustain_ = {};
        const bool shared = shared_ready_;
        shared_ready_ = false;
        onsets_.clear();
        if (modulated_) {
            for (const auto id : {control_pitch_bend, control_volume, control_expression})
                if (const auto* lane = find_control(source, id)) own_.push_back({id, resolve_points(timing_, lane->points, start)});
            if (const auto* lane = find_control(source, control_sustain)) {
                sustain_ = resolve_points(timing_, lane->points, start);
                for (const auto& note : source.notes) onsets_[note.data.pitch].push_back(note.data.start);
                for (auto& [pitch, list] : onsets_) std::ranges::sort(list);
            }
        }
        // Placements without controls of their own share the signal of the track's automation.
        if (!own_.empty()) signal_ready_ = false;
        else if (shared) shared_ready_ = true;
        else signal_ready_ = false;
    }

    // The frame where a note lets go: at its end, or when the sustain pedal rises after it or its key is struck again.
    std::uint64_t release(const NoteData& note, std::uint64_t end) const {
        if (sustain_.empty() || down(end) == false) return end;
        auto limit = timing_.frame({start_.value + source_->length.value}).value;
        const auto& same = onsets_.at(note.pitch);
        if (const auto next = std::ranges::lower_bound(same, Tick{note.start.value + note.duration.value}); next != same.end())
            limit = std::min(limit, timing_.frame({start_.value + next->value}).value);
        for (auto i = std::ranges::upper_bound(sustain_.frames, end) - sustain_.frames.begin();
             i < std::ssize(sustain_.frames) && sustain_.frames[static_cast<std::size_t>(i)] < limit; ++i)
            if (const auto at = sustain_.frames[static_cast<std::size_t>(i)]; !down(at)) return std::max(end, at);
        return std::max(end, limit);
    }

    // The instrument as its parameters stand when a note starts.
    const PreparedInstrument& instrument(std::uint64_t begin) {
        if (latched_.empty()) return instrument_;
        std::vector<double> key;
        for (const auto& lane : latched_) {
            const auto& d = *lane.descriptor;
            auto value = std::clamp(scale_value(d.scale, d.minimum, d.maximum, lane.curve.at(begin)), d.minimum, d.maximum);
            if (d.kind == ParameterKind::integer) value = std::round(value);
            key.push_back(value);
        }
        if (const auto known = prepared_.find(key); known != prepared_.end()) return known->second;
        if (prepared_.size() == 1024) prepared_.clear();
        auto state = state_;
        for (std::size_t i = 0; i < latched_.size(); ++i) write(state, *latched_[i].descriptor, key[i]);
        PreparedInstrument result;
        try { result = build_(state); }
        catch (const Error& error) {
            // Values that exclude each other, such as a start after the end, leave the note as the device is set.
            if (error.code != ErrorCode::invalid) throw;
            result = instrument_;
        }
        return prepared_.emplace(std::move(key), std::move(result)).first->second;
    }

    NoteModulation modulation(std::uint64_t begin) {
        if (!signal_ready_) {
            signal_ = build_signal();
            signal_ready_ = true;
            shared_ready_ = own_.empty();
        }
        return {signal_, begin};
    }

private:
    struct Lane { const ParameterDescriptor* descriptor; AutomationCurve curve; double still; };
    struct Control { unsigned id; AutomationCurve curve; };

    double number(std::string_view id) const {
        const auto* value = device_value(state_, id);
        return value ? std::visit([](auto item) { return static_cast<double>(item); }, *value) : 0;
    }
    static void write(DeviceState& state, const ParameterDescriptor& descriptor, double value) {
        for (auto& parameter : state.parameters)
            if (parameter.id == descriptor.id) {
                if (descriptor.kind == ParameterKind::integer) parameter.value = static_cast<std::int32_t>(std::lround(value));
                else parameter.value = value;
            }
    }
    bool down(std::uint64_t frame) const noexcept { return sustain_.at(frame) >= 64; }

    Modulation::Point sample(std::uint64_t frame) const {
        double semitones = 0, decibels = 0, gain = 1;
        for (const auto& lane : moving_) {
            const auto& d = *lane.descriptor;
            const auto value = std::clamp(scale_value(d.scale, d.minimum, d.maximum, lane.curve.at(frame)), d.minimum, d.maximum);
            if (d.response == ParameterResponse::semitones) semitones += value - lane.still;
            else if (d.response == ParameterResponse::cents) semitones += (value - lane.still) / 100;
            else if (d.response == ParameterResponse::decibels) decibels += value - lane.still;
            else gain *= value / lane.still;
        }
        for (const auto& control : own_) {
            const auto value = static_cast<double>(control.curve.at(frame));
            if (control.id == control_pitch_bend) semitones += value / pitch_bend_limit * bend_range_;
            else gain *= value / 127 * (value / 127);
        }
        return {0, static_cast<float>(std::exp2(semitones / 12)), static_cast<float>(gain * std::pow(10, decibels / 20))};
    }

    std::shared_ptr<const Modulation> build_signal() {
        if (moving_.empty() && own_.empty()) return {};
        // Only the frames where something moves need cells.
        auto first = std::numeric_limits<std::uint64_t>::max();
        std::uint64_t last = 0;
        const auto cover = [&](const AutomationCurve& curve) {
            first = std::min(first, curve.frames.front());
            last = std::max(last, curve.frames.back());
        };
        for (const auto& lane : moving_) cover(lane.curve);
        for (const auto& control : own_) cover(control.curve);
        if (!own_.empty()) {
            const auto begin = timing_.frame(start_).value;
            const auto end = timing_.frame({start_.value + source_->length.value}).value + tail_;
            first = std::clamp(first, begin, end);
            last = std::clamp(last, begin, end);
        }
        const auto cells = static_cast<std::size_t>((last - first + Modulation::cell_frames - 1) / Modulation::cell_frames + 1);
        if (cells > max_modulation_cells - used_)
            throw RenderLimitError("modulationCells", std::to_string(used_ + cells), std::to_string(max_modulation_cells));
        used_ += cells;
        std::vector<Modulation::Point> points(cells);
        for (std::size_t i = 0; i < cells; ++i) points[i] = sample(first + i * Modulation::cell_frames);
        return std::make_shared<const Modulation>(first, std::move(points));
    }

    const TempoIndex& timing_;
    std::uint64_t tail_;
    bool modulated_;
    DeviceState state_;
    std::size_t& used_;
    Prepare build_;
    double bend_range_{};
    std::vector<Lane> latched_, moving_;
    PreparedInstrument instrument_;
    std::map<std::vector<double>, PreparedInstrument> prepared_;

    const MidiSource* source_{};
    Tick start_{};
    std::vector<Control> own_;
    AutomationCurve sustain_;
    std::map<unsigned, std::vector<Tick>> onsets_;
    std::shared_ptr<const Modulation> signal_;
    bool signal_ready_{}, shared_ready_{};
};

} // namespace kj
