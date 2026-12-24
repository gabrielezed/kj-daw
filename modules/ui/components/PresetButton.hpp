#pragma once

#include "../core/Paths.hpp"
#include "../core/Text.hpp"
#include "../core/WorkspaceState.hpp"
#include "../theme/Theme.hpp"

#include <kj/api.hpp>

namespace kj::ui {

// ADR-079: the presets of one device, from the user's library. Slot 0 is the track instrument. Applying one is a normal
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
    std::function<void(const juce::String&)> done; // What an import or export did.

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

    // ADR-080: files that other hosts read too. The plug-in answers on a worker, so the result arrives later.
    void import_file(const InstrumentProvider& provider, const std::filesystem::path& path) {
        const auto file = std::make_shared<LocalMediaFile>(open_preset_file(provider, path));
        const auto name = path.stem().u8string();
        const auto result = std::make_shared<DeviceState>();
        state.preset_work.start([result, file, &provider] { *result = read_preset_file(provider, *file); },
            finish([this, result, &provider, name = std::string(name.begin(), name.end())] {
                const bool effect = state.devices.processor_effect(provider.id) == &provider;
                state.presets.save(name, effect, *result, provider.fingerprint);
                return "Imported the preset  /  " + juce::String::fromUTF8(name.c_str());
            }));
    }
    void export_file(const InstrumentProvider& provider, const std::string& preset, const std::filesystem::path& path, bool replace) {
        const auto bytes = std::make_shared<std::vector<std::uint8_t>>();
        state.preset_work.start([bytes, stored = state.presets.find(preset), &provider] { *bytes = encode_preset_file(provider, stored); },
            finish([bytes, path, replace] {
                write_preset_file(path, *bytes, replace);
                return "Exported the preset  /  " + juce_path(path).getFileName();
            }));
    }

private:
    WorkspaceState& state;
    Theme& theme;
    std::unique_ptr<juce::FileChooser> chooser;

    std::function<void(std::exception_ptr)> finish(std::function<juce::String()> action) {
        const juce::Component::SafePointer<PresetButton> guard(this);
        return [guard, action = std::move(action)](std::exception_ptr error) {
            if (!guard) return;
            guard->perform([&] {
                if (error) std::rethrow_exception(error);
                const auto text = action();
                if (guard->done) guard->done(text);
            });
        };
    }

    void choose(int flags, const juce::String& title, const juce::File& start, const InstrumentProvider& provider,
                std::function<void(const juce::File&)> use) {
        chooser = std::make_unique<juce::FileChooser>(title, start, "*" + juce::String(std::string(provider.preset_files->extension)));
        const juce::Component::SafePointer<PresetButton> guard(this);
        chooser->launchAsync(flags | juce::FileBrowserComponent::canSelectFiles, [guard, use = std::move(use)](const juce::FileChooser& dialog) {
            const auto file = dialog.getResult();
            if (guard && file != juce::File{}) guard->perform([&] { use(file); });
        });
    }
    void choose_import(const InstrumentProvider& provider) {
        choose(juce::FileBrowserComponent::openMode, "Import preset file", {}, provider,
               [this, &provider](const juce::File& file) { import_file(provider, file_path(file)); });
    }
    void choose_export(const InstrumentProvider& provider, const PresetInfo& preset) {
        const auto extension = juce::String(std::string(provider.preset_files->extension));
        const auto start = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
            .getChildFile(juce::File::createLegalFileName(juce::String::fromUTF8(preset.name.c_str())) + extension);
        choose(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, "Export preset file", start, provider,
               [this, &provider, extension, id = preset.id](const juce::File& selected) {
            const auto file = selected.hasFileExtension(extension) ? selected : selected.getSiblingFile(selected.getFileName() + extension);
            // The dialog confirmed replacing the selected name only, before the extension was added.
            export_file(provider, id, file_path(file), file == selected);
        });
    }

    void perform(const std::function<void()>& action) {
        try { action(); } catch (const std::exception& e) { if (report) report(error_text(e)); }
    }

    static constexpr int first = 3, actions = 4; // Menu IDs: four per preset after the fixed items.

    void open() { perform([this] { show(); }); }

    void show() {
        const auto at = target ? target() : std::nullopt;
        if (!at) return;
        const auto device = find_device(*state.view.project, state.devices, at->channel, at->slot.value);
        auto presets = state.presets.list();
        std::erase_if(presets, [&](const PresetInfo& item) { return item.type != device.provider->id || item.effect != (at->slot.value != 0); });
        juce::PopupMenu menu, rename, remove, export_menu;
        menu.addItem(1, "Save as Preset...");
        menu.addSeparator();
        for (std::size_t i = 0; i < presets.size(); ++i) {
            const auto label = juce::String::fromUTF8(presets[i].name.c_str());
            const bool other = presets[i].build != device.provider->fingerprint;
            const auto id = static_cast<int>(i) * actions + first;
            menu.addItem(id, other ? label + "   (saved with another version)" : label);
            rename.addItem(id + 1, label);
            remove.addItem(id + 2, label);
            export_menu.addItem(id + 3, label);
        }
        if (presets.empty()) menu.addItem(-1, "No presets for this device yet", false);
        menu.addSeparator();
        menu.addSubMenu("Rename", rename, !presets.empty());
        menu.addSubMenu("Remove", remove, !presets.empty());
        if (device.provider->preset_files) {
            const auto kind = juce::String(std::string(device.provider->preset_files->extension));
            const bool idle = !state.preset_work.busy();
            menu.addSeparator();
            menu.addItem(2, "Import " + kind + " File...", idle);
            menu.addSubMenu("Export " + kind + " File", export_menu, idle && !presets.empty());
        }
        const juce::Component::SafePointer<PresetButton> guard(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
            [guard, at = *at, provider = device.provider, presets = std::move(presets), revision = state.view.revision, generation = state.generation](int choice) {
                if (!guard || choice <= 0) return;
                if (choice == 1) {
                    if (guard->current(revision, generation))
                        guard->ask_name("Save as Preset", {}, [guard, at, revision, generation](const std::string& name) {
                            if (guard->current(revision, generation)) guard->save(at, name);
                        });
                    return;
                }
                if (choice == 2) {
                    guard->perform([&] { guard->choose_import(*provider); });
                    return;
                }
                const auto& preset = presets[static_cast<std::size_t>(choice - first) / actions];
                const auto action = (choice - first) % actions;
                if (action == 0) {
                    if (guard->current(revision, generation) && guard->apply) guard->apply(command(at, preset.id));
                } else if (action == 1) {
                    guard->ask_name("Rename Preset", juce::String::fromUTF8(preset.name.c_str()), [guard, id = preset.id](const std::string& name) {
                        guard->state.presets.rename(id, name);
                    });
                } else if (action == 3) {
                    guard->perform([&] { guard->choose_export(*provider, preset); });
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
