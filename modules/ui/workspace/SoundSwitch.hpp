#pragma once

#include "../arrangement/PartVariants.hpp"
#include "../components/VariantControl.hpp"
#include "../core/WorkspaceState.hpp"

// VARIANT-002 (ADR-128): the switch between the sounds of one channel or of the whole mix, in the mixer.
namespace kj::ui {

// The variants of the sound of a channel. Without one, those of the whole mix, which the master shares with another channel.
inline VariantChoice sound_choice(const Project& project, std::optional<std::uint64_t> channel) {
    const auto has = [](const SoundPart& part, VariantId id) {
        return part.active == id || std::ranges::find(part.versions, id, &SoundVersion::variant) != part.versions.end();
    };
    std::vector<const SoundPart*> parts;
    for (const auto& part : project.sounds)
        if (!channel || part.channel == *channel) parts.push_back(&part);
    VariantChoice result;
    const auto offer = [&](VariantId id, bool away) {
        const bool plays = std::ranges::any_of(parts, [&](const SoundPart* part) { return part->active == id; });
        (away && !plays ? result.away : result.offered).push_back(id);
    };
    offer({}, false);
    for (const auto& variant : project.part_variants) {
        const auto holders = std::ranges::count_if(parts, [&](const SoundPart* part) { return has(*part, variant.id); });
        const bool master = !channel && !parts.empty() && parts.front()->channel == 0 && has(*parts.front(), variant.id);
        if (channel ? holders > 0 : master && holders > 1) offer(variant.id, variant.away);
    }
    // A channel that is newer than every mix has a sound of its own, which the mix does not name.
    std::erase_if(parts, [&](const SoundPart* part) {
        return !channel && std::ranges::none_of(result.offered, [&](VariantId id) { return id.value && has(*part, id); });
    });
    if (parts.empty()) result.active = VariantId{};
    else if (std::ranges::all_of(parts, [&](const SoundPart* part) { return part->active == parts.front()->active; })) result.active = parts.front()->active;
    return result;
}

// Whether channels play sounds of different variants, so that no variant names what is heard.
inline bool mixed_sounds(const Project& project) {
    const auto original = [&](std::uint64_t channel) { return std::ranges::find(project.sounds, channel, &SoundPart::channel) == project.sounds.end(); };
    if (project.sounds.empty()) return false;
    const auto first = project.sounds.front().active;
    if (std::ranges::any_of(project.sounds, [&](const SoundPart& part) { return part.active != first; })) return true;
    return first.value && (original(0) || std::ranges::any_of(project.tracks, [&](const Track& track) { return original(track.id.value); }) ||
                           std::ranges::any_of(project.groups, [&](const Group& group) { return original(group.id.value); }));
}

class SoundSwitch final : public VariantControl {
public:
    // Without a channel it is the switch of the whole mix.
    SoundSwitch(Theme& appearance, std::optional<std::uint64_t> covers) : VariantControl(appearance), channel(covers) {
        setTitle(channel ? "Sound variant" : "Mix variant");
    }
    const std::optional<std::uint64_t> channel;
    std::function<void(VariantId)> choose;
    std::function<juce::PopupMenu(const VariantChoice&)> build_menu;

    // `original` while O is held and this plays Original.
    void show(const Project& project, const juce::String& what, bool original) {
        choice = sound_choice(project, channel);
        names.clear();
        for (const auto id : choice.offered) names.push_back(variant_name(project, id));
        hearing_original = original;
        current = choice.active && choice.index() < names.size() ? std::optional(choice.index()) : std::nullopt;
        const auto name = current ? text_of(names[*current]) + ", " + count() : juce::String("different variants");
        setTooltip(!several() ? "Try another sound for " + what + ", with its fader, effects and automation. What you hear now stays as it is, and you go on with a copy."
                              : "Sound of " + what + ": " + name + "\nThe arrows change it. Click the name for the list.");
        setDescription(several() ? name : juce::String("One sound"));
        repaint();
    }
    juce::PopupMenu menu() override { return build_menu ? build_menu(choice) : juce::PopupMenu(); }

private:
    VariantChoice choice;
    bool hearing_original{};

    void choose_index(std::size_t index) override {
        if (choose) choose(choice.offered[index]);
    }
    // A strip is narrow, so the name comes before the number. The tooltip has both.
    juce::String shown(int room) const override {
        if (hearing_original) return "Original";
        if (!current) return "Mixed";
        const auto name = text_of(names[*current]);
        if (width_of(name + tail()) <= room) return name + tail();
        if (width_of(name) <= room) return name;
        const auto shorter = cut(name, {}, room);
        return shorter.isEmpty() ? count() : shorter;
    }
};

} // namespace kj::ui
