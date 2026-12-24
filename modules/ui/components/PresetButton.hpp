#pragma once

#include "../core/Text.hpp"
#include "../core/WorkspaceState.hpp"
#include "../theme/Theme.hpp"

#include <kj/api.hpp>

namespace kj::ui {

// ADR-076: the presets of one device, from the user's library. Slot 0 is the track instrument. Applying one is a normal
// undoable edit. Saving, renaming and removing change only the library.
class PresetButton final : public juce::TextButton {
public:
    struct Target {
        std::uint64_t channel{};
        SlotId slot{};
        bool operator==(const Target&) const = default;
    };
    std::function<std::optional<Target>()> target;
    std::function<void(Command)> apply;
    std::function<void(const juce::String&)> report;

    PresetButton(WorkspaceState& workspace, Theme& appearance) : juce::TextButton("Presets"), state(workspace), theme(appearance) {
        setTooltip("Save this sound, or recall one that you saved for the same device");
        onClick = [this] { open(); };
    }

    // Saves what the project holds, so an editor with unapplied changes has to be applied or closed first.
    void save(Target at, const std::string& name) {
        const std::array guard{command(at, {})};
        state.check_edit(guard);
        const auto device = find_device(*state.view.project, state.devices, at.channel, at.slot.value);
        state.presets.save(name, at.slot.value != 0, device.effective, device.provider->fingerprint);
    }

    static Command command(Target at, const std::string& preset) {
        if (at.slot.value) return ApplyInsertPreset{at.channel, at.slot, preset};
        return ApplyDevicePreset{TrackId{at.channel}, preset};
    }

private:
    WorkspaceState& state;
    Theme& theme;

    void perform(const std::function<void()>& action) {
        try { action(); } catch (const std::exception& e) { if (report) report(error_text(e)); }
    }

    void open() { perform([this] { show(); }); }

    void show() {
        const auto at = target ? target() : std::nullopt;
        if (!at) return;
        const auto device = find_device(*state.view.project, state.devices, at->channel, at->slot.value);
        auto presets = state.presets.list();
        std::erase_if(presets, [&](const PresetInfo& item) { return item.type != device.provider->id || item.effect != (at->slot.value != 0); });
        juce::PopupMenu menu, rename, remove;
        menu.addItem(1, "Save as Preset...");
        menu.addSeparator();
        for (std::size_t i = 0; i < presets.size(); ++i) {
            const auto label = juce::String::fromUTF8(presets[i].name.c_str());
            const bool other = presets[i].build != device.provider->fingerprint;
            const auto id = static_cast<int>(i) * 3 + 2;
            menu.addItem(id, other ? label + "   (saved with another version)" : label);
            rename.addItem(id + 1, label);
            remove.addItem(id + 2, label);
        }
        if (presets.empty()) menu.addItem(-1, "No presets for this device yet", false);
        menu.addSeparator();
        menu.addSubMenu("Rename", rename, !presets.empty());
        menu.addSubMenu("Remove", remove, !presets.empty());
        const juce::Component::SafePointer<PresetButton> guard(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
            [guard, at = *at, presets = std::move(presets), revision = state.view.revision, generation = state.generation](int choice) {
                if (!guard || choice <= 0) return;
                if (choice == 1) {
                    if (guard->current(revision, generation))
                        guard->ask_name("Save as Preset", {}, [guard, at, revision, generation](const std::string& name) {
                            if (guard->current(revision, generation)) guard->save(at, name);
                        });
                    return;
                }
                const auto& preset = presets[static_cast<std::size_t>(choice - 2) / 3];
                const auto action = (choice - 2) % 3;
                if (action == 0) {
                    if (guard->current(revision, generation) && guard->apply) guard->apply(command(at, preset.id));
                } else if (action == 1) {
                    guard->ask_name("Rename Preset", juce::String::fromUTF8(preset.name.c_str()), [guard, id = preset.id](const std::string& name) {
                        guard->state.presets.rename(id, name);
                    });
                } else {
                    guard->perform([&] { guard->state.presets.remove(preset.id); });
                }
            });
    }

    bool current(Revision revision, std::uint64_t generation) const {
        if (state.view.revision == revision && state.generation == generation) return true;
        if (report) report("The project changed. Open the presets again.");
        return false;
    }

    void ask_name(const juce::String& title, const juce::String& initial, std::function<void(const std::string&)> submit) {
        auto* dialog = new juce::AlertWindow(title, {}, juce::MessageBoxIconType::NoIcon, this);
        dialog->setLookAndFeel(&theme);
        dialog->addTextEditor("value", initial, "Name");
        dialog->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
        dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        const juce::Component::SafePointer<PresetButton> guard(this);
        const juce::Component::SafePointer<juce::AlertWindow> window(dialog);
        dialog->enterModalState(true, juce::ModalCallbackFunction::create([guard, window, submit = std::move(submit)](int result) {
            if (result != 1 || !guard || !window) return;
            guard->perform([&] { submit(window->getTextEditorContents("value").trim().toStdString()); });
        }), true);
    }
};

} // namespace kj::ui
