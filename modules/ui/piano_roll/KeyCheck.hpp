#pragma once

#include "../core/Text.hpp"
#include "../core/WorkspaceState.hpp"

#include <kj/key_check.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <functional>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace kj::ui {

// Workspace-only key check state shown by the Piano Roll (exception 1 of the coverage invariant).
struct KeyCheckState {
    std::optional<KeySignature> key;
    std::optional<PitchMapping> mapping;
    bool pending{};

    bool active() const noexcept { return key.has_value(); }

    std::optional<PitchKeyCheck> check(unsigned written_pitch) const noexcept {
        if (!key || !mapping || !mapping->fixed) return std::nullopt;
        return check_pitch_in_key(*mapping, *key, written_pitch);
    }

    juce::String status_text() const {
        if (!key) return {};
        if (pending) return "Checking key...";
        if (!mapping) return {};
        if (!mapping->fixed) return "Key check unavailable: " + juce::String(mapping->reason);
        if (mapping->uncertain) return "Uncertain root";
        return {};
    }

    juce::String tooltip_for_note(unsigned written_pitch) const {
        if (!key) return {};
        if (pending) return "Checking pitch mapping...";
        if (!mapping) return {};
        if (!mapping->fixed) return "Key check unavailable: " + juce::String(mapping->reason);
        const auto result = check_pitch_in_key(*mapping, *key, written_pitch);
        juce::String tip = juce::String(midi_note_name(static_cast<int>(written_pitch)));
        if (result.heard_note != static_cast<int>(written_pitch) || std::abs(result.heard_cents) >= 5) {
            tip += " -> heard " + juce::String(midi_note_name(result.heard_note));
            if (std::abs(result.heard_cents) >= 5)
                tip += " (" + juce::String(result.heard_cents > 0 ? "+" : "") + juce::String(result.heard_cents) + " ct)";
        }
        tip += result.in_key ? "  (in " : "  (outside ";
        tip += juce::String(key->label()) + ")";
        if (mapping->uncertain) tip += "  - uncertain root";
        return tip;
    }
};

// Computes and caches a track's PitchMapping away from the message thread when it reads audio.
// Kept until the track's instrument state or bound audio changes; results for older revisions or other clips are dropped.
class PitchMappingCache final {
public:
    void update(const WorkspaceState& state, const ClipView& view, bool enabled, std::function<void()> on_ready) {
        if (!enabled) {
            ++requests;
            pending = false;
            return;
        }
        Key next;
        next.generation = state.generation;
        next.track = view.track ? view.track->id : TrackId{};
        next.instrument = view.track ? view.track->instrument : DeviceState{};
        for (const auto& binding : next.instrument.audio_bindings) {
            const auto* asset = find_asset(*state.view.project, binding.asset);
            next.audio.emplace_back(binding.asset, asset ? asset->content : nullptr);
        }

        const auto clip_id = state.selection.clip;
        const auto source_id = view.source ? view.source->id : SourceId{};
        if (has_key && next == cached_key) {
            if (!pending && cached.has_value()) return;
            if (pending && pending_revision == state.view.revision && pending_clip == clip_id && pending_source == source_id)
                return;
        }

        cached_key = next;
        has_key = true;

        bool reads_audio = false;
        if (!audio_only(next.instrument)) {
            if (const auto* provider = state.devices.resolve(next.instrument))
                reads_audio = provider->pitch_mapping != nullptr && !provider->audio_bindings.empty();
        }
        if (!reads_audio) {
            ++requests;
            pending = false;
            try {
                cached = instrument_pitch_mapping(*state.view.project, state.devices, next.instrument);
            } catch (const std::exception& failure) {
                cached = PitchMapping{false, true, 0.0, false, error_text(failure).toStdString()};
            }
            return;
        }

        cached.reset();
        pending = true;
        pending_revision = state.view.revision;
        pending_clip = clip_id;
        pending_source = source_id;
        const auto req = ++requests;
        auto project = state.view.project;
        const auto* devices = &state.devices;
        auto instrument = next.instrument;
        worker = std::jthread([self = juce::WeakReference<PitchMappingCache>(this), project = std::move(project), devices,
                               instrument = std::move(instrument), req, target_key = std::move(next),
                               on_complete = std::move(on_ready)]() mutable {
            PitchMapping computed{};
            try {
                computed = instrument_pitch_mapping(*project, *devices, instrument);
            } catch (const std::exception& failure) {
                computed = PitchMapping{false, true, 0.0, false, error_text(failure).toStdString()};
            }
            juce::MessageManager::callAsync([weak = std::move(self), delivered_req = req, delivered_key = std::move(target_key),
                                             delivered_result = std::move(computed),
                                             callback = std::move(on_complete)]() mutable {
                if (!weak || weak->requests != delivered_req || !weak->has_key || weak->cached_key != delivered_key) return;
                weak->cached = std::move(delivered_result);
                weak->pending = false;
                if (callback) callback();
            });
        });
    }

    void stop() {
        ++requests;
        pending = false;
        worker = {};
    }

    bool busy() const noexcept { return pending; }
    const std::optional<PitchMapping>& mapping() const noexcept { return cached; }

private:
    struct Key {
        std::uint64_t generation{};
        TrackId track{};
        DeviceState instrument{};
        std::vector<std::pair<AudioAssetId, std::shared_ptr<const AudioAssetContent>>> audio{};
        bool operator==(const Key&) const = default;
    };

    bool has_key{};
    Key cached_key;
    std::optional<PitchMapping> cached;
    bool pending{};
    Revision pending_revision{};
    ClipId pending_clip{};
    SourceId pending_source{};
    std::uint64_t requests{};
    std::jthread worker;
    JUCE_DECLARE_WEAK_REFERENCEABLE(PitchMappingCache)
};

} // namespace kj::ui
