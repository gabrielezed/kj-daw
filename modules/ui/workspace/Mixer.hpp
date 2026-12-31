#pragma once

#include "../components/AskText.hpp"
#include "../components/ChainPower.hpp"
#include "../components/LampButton.hpp"
#include "../components/LoadReadout.hpp"
#include "../components/TimeGrid.hpp"
#include "../core/WorkspaceState.hpp"
#include "../core/Text.hpp"
#include "../transport/Transport.hpp"
#include "FxChain.hpp"
#include "KeptTime.hpp"
#include "SignalPath.hpp"
#include "SoundSwitch.hpp"

#include <kj/rendered_audio.hpp>

namespace kj::ui {

class Mixer final : public juce::Component {
public:
    // Controls that every strip shows also at rest. Otherwise a strip shows what is in use or differs from the usual state,
    // and the rest while the mouse is over it or it is selected (UX-011).
    struct AlwaysShown {
        bool effects{}, output{}, polarity{}, pan{};
        int bits() const { return effects | output << 1 | polarity << 2 | pan << 3; }
        static AlwaysShown from(int bits) { return {(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0}; }
    };

private:
    // Names where a channel plays, and leads to that strip.
    struct RouteLink final : juce::Button {
        explicit RouteLink(Theme& appearance) : Button("Output"), theme(appearance) { setWantsKeyboardFocus(true); }
        void paintButton(juce::Graphics& g, bool hover, bool) override {
            const bool lit = isEnabled() && (hover || hasKeyboardFocus(false));
            ui::text(g, juce::String::charToString(0x2192) + " " + target, getLocalBounds(), lit ? theme.colors.accent : isEnabled() ? theme.colors.ink : theme.colors.muted, 12,
                     isEnabled(), juce::Justification::centred);
        }
        void show(const juce::String& name, bool leads) {
            target = name;
            setTitle("Output: " + name);
            setTooltip(leads ? "Plays into " + name + ". Click to go to its strip." : "Plays into " + name);
            setEnabled(leads);
            setMouseCursor(leads ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
            repaint();
        }
        Theme& theme;
        juce::String target;
    };

    class Strip final : public juce::Component {
    public:
        // A `whole` strip, as in the window of a channel, always shows everything.
        Strip(Mixer& workspace, TrackId track, GroupId bus = {}, bool whole = false) : id(track), group(bus), mixer(workspace), is_group(bus.value != 0),
            complete(whole), route(workspace.theme),
            sound(workspace.theme, bus.value ? bus.value : track.value),
            polarity(workspace.theme, juce::String::charToString(0x00d8), "Invert the polarity of the track before its effects, for example of a microphone that thins out the others") {
            addMouseListener(&watch, true);
            addAndMakeVisible(name);
            // Channel 0 is the master bus.
            fx.onClick = [this] {
                const auto channel = is_group ? group.value : id.value;
                if ((channel || !is_group) && mixer.open_fx) mixer.open_fx(channel);
            };
            addAndMakeVisible(fx);
            power.onClick = [this] {
                mixer.commit(BypassEffects{is_group ? group.value : id.value, power.getToggleState()}, mixer.state.view.revision);
            };
            addChildComponent(power);
            automated.setClickingTogglesState(false);
            automated.setToggleState(true, juce::dontSendNotification);
            automated.onClick = [this] { if (mixer.show_automation) mixer.show_automation(is_group ? group.value : id.value); };
            addChildComponent(automated);
            name.onClick = [this] {
                if (is_group) { mixer.path.inspect(group); return; }
                if (id.value == 0) return;
                mixer.path.follow_track();
                mixer.state.selection.choose(id, {}, false);
                mixer.state.selection.piano = false;
                mixer.state.publish();
            };
            const bool is_master = id.value == 0 && !is_group;
            name.setVisible(!is_master);
            route.onClick = [this] { mixer.go_to(target); };
            addChildComponent(route);
            mixer.connect(sound);
            addChildComponent(sound);
            if (is_master) {
                mixer.connect(mix_sound);
                addChildComponent(mix_sound);
            }
            gain.setTitle(is_master ? "Master gain" : is_group ? "Group gain" : "Track gain");
            gain.setWantsKeyboardFocus(true);
            gain.setRange(silent_gain / 100.0, max_gain / 100.0, 0.01);
            gain.setDoubleClickReturnValue(true, 0);
            gain.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 84, 23);
            gain.textFromValueFunction = [this](double value) -> juce::String {
                if (value < min_gain / 100.0) return compact ? "-inf" : "-inf dB";
                return compact ? juce::String(value, 1) : juce::String(value, 2) + " dB";
            };
            gain.valueFromTextFunction = [](const juce::String& value) {
                return value.containsIgnoreCase("inf") ? silent_gain / 100.0 : value.getDoubleValue();
            };
            gain.updateText();
            addAndMakeVisible(gain);
            bind(gain, gain_gesture, [this, track](double value) -> Command {
                if (is_group) return SetGroupGain{group, static_cast<int>(std::lround(100 * value))};
                const auto db = static_cast<int>(std::lround(100 * value));
                if (track.value == 0) return SetMasterGain{db};
                return SetTrackGain{track, db};
            });
            if (is_master || is_group) return;
            pan.setTitle("Track pan");
            pan.setTooltip("Pan. Drag up or down, double-click to center.");
            pan.setWantsKeyboardFocus(true);
            pan.setRange(-100, 100, 1);
            pan.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
            pan.setMouseDragSensitivity(160);
            pan.setDoubleClickReturnValue(true, 0);
            pan.setTextBoxStyle(juce::Slider::TextBoxRight, false, 42, 20);
            // Show positions as REAPER does: C at the center, then L or R with the percentage.
            pan.textFromValueFunction = [](double value) -> juce::String {
                const auto amount = static_cast<int>(std::lround(std::abs(value)));
                return amount == 0 ? juce::String("C") : juce::String(value < 0 ? "L" : "R") + juce::String(amount);
            };
            pan.valueFromTextFunction = [](const juce::String& text) {
                const auto trimmed = text.trim().toUpperCase();
                const auto amount = std::clamp(trimmed.retainCharacters("0123456789.").getDoubleValue(), 0.0, 100.0);
                return trimmed.startsWith("L") ? -amount : trimmed.startsWith("R") ? amount : trimmed.startsWith("-") ? -amount : amount;
            };
            pan.updateText();
            bind(pan, pan_gesture, [track](double value) -> Command {
                return SetTrackPan{track, static_cast<int>(std::lround(value * 10))};
            });
            instrument.onClick = [this] { if (mixer.edit_instrument) mixer.edit_instrument(id); };
            mute.setClickingTogglesState(true);
            solo.setClickingTogglesState(true);
            solo.setTooltip("Hear only the soloed tracks. For listening: no undo step, and exports ignore it unless you ask");
            mute.onClick = [this] { mixer.commit(SetTrackMute{id, mute.getToggleState()}, mixer.state.view.revision); };
            solo.onClick = [this] { mixer.commit(SetTrackSolo{id, solo.getToggleState()}, mixer.state.view.revision); };
            polarity.setTitle("Invert polarity");
            polarity.setClickingTogglesState(true);
            polarity.onClick = [this] { mixer.commit(SetTrackPolarity{id, polarity.getToggleState()}, mixer.state.view.revision); };
            for (juce::Component* control : std::array<juce::Component*, 5>{&instrument, &pan, &mute, &solo, &polarity})
                addAndMakeVisible(control);
            mute.setTitle("Mute");
            solo.setTitle("Solo");
        }

        ~Strip() override {
            if ((gain_gesture || pan_gesture) && mixer.preview) mixer.preview(nullptr);
        }

        // Escape abandons the drag: the level returns and nothing commits.
        bool keyPressed(const juce::KeyPress& key) override {
            if (key != juce::KeyPress::escapeKey || (!gain_gesture && !pan_gesture)) return false;
            cancelled = true;
            if (mixer.preview) mixer.preview(nullptr);
            return true;
        }

        void title(const juce::String& full) {
            name.setButtonText(full.length() > 12 ? full.substring(0, 10) + ".." : full);
            name.setTitle(full);
            name.setTooltip(full + "\nDouble-click for every setting of the channel. Right-click for more.");
        }

        void refresh_group(const Group& item) {
            title(juce::String(item.name));
            describe(item.inserts, item.effects_bypass, {});
            find_lanes(item.automation);
            show_sound();
            name.setToggleState(!complete && mixer.path.group() == group, juce::dontSendNotification);
            if (!gain_gesture) gain.setValue(item.gain / 100.0, juce::dontSendNotification);
            show_controls();
        }

        void refresh(const Track* track, int master_gain) {
            title(track ? juce::String(track->name) : "Master");
            name.setToggleState(!complete && track && !mixer.path.group().value && mixer.state.selection.track == id, juce::dontSendNotification);
            if (!gain_gesture)
                gain.setValue((track ? track->mix.gain : master_gain) / 100.0, juce::dontSendNotification);
            if (!track) describe(mixer.state.view.project->master_inserts, mixer.state.view.project->master_effects_bypass, {});
            find_lanes(track ? track->automation : mixer.state.view.project->master_automation);
            show_sound();
            if (track) {
                describe(track->inserts, track->effects_bypass, track->output);
                instrument.setButtonText(juce::String(device_label(mixer.state.devices, track->instrument)));
                if (!pan_gesture) pan.setValue(track->mix.pan / 10.0, juce::dontSendNotification);
                mute.setToggleState(track->mix.mute, juce::dontSendNotification);
                polarity.setToggleState(track->mix.inverted, juce::dontSendNotification);
                solo.setToggleState(track->mix.solo, juce::dontSendNotification);
                show_sends(*track);
            }
            show_controls();
            repaint();
        }

        // The switch of the sound of this channel and, on the master, of the whole mix.
        void show_sound() {
            const auto& project = *mixer.state.view.project;
            const auto heard = [&](const SoundSwitch& control) { return mixer.hearing_original && *mixer.hearing_original == control.channel; };
            const bool main = !id.value && !is_group;
            sound.show(project, main ? juce::String("the master") : name.getTitle(), heard(sound));
            if (!main) return;
            mix_sound.show(project, "the whole mix", heard(mix_sound));
        }

        void show_sends(const Track& track) {
            send_count = track.sends.size();
            while (sends.size() < send_count) {
                auto& row = sends.emplace_back(std::make_unique<SendRow>(mixer.state, mixer.theme, false));
                row->apply = [this](Command command, Revision base) { mixer.commit(std::move(command), base); };
                row->preview = [this](const Command* command) { if (mixer.preview) mixer.preview(command); };
                row->follow = [this](GroupId destination) { mixer.go_to(destination); };
                addChildComponent(*row);
                row->sendLookAndFeelChange();
            }
            for (std::size_t i = 0; i < send_count; ++i) sends[i]->refresh(track, track.sends[i]);
            place_sends();
        }

        // The A LED lights when any lane drives this channel, and opens its lanes.
        void find_lanes(const std::vector<Automation>& lanes) {
            const auto mix = [&](std::string_view parameter) -> std::optional<Automation> {
                const auto found = std::ranges::find_if(lanes, [&](const Automation& lane) {
                    return lane.slot.value == 0 && lane.parameter == parameter;
                });
                return found == lanes.end() ? std::nullopt : std::optional(*found);
            };
            gain_lane = mix("gain");
            pan_lane = mix("pan");
            automated.setVisible(!lanes.empty());
            automated.setTitle("Show automation");
            automated.setTooltip(juce::String(static_cast<int>(lanes.size())) + (lanes.size() == 1 ? " automation lane" : " automation lanes") +
                                 (gain_lane ? ". The arrow beside the fader shows the volume lane, which plays before the fader." : "") +
                                 " Click to show.");
        }

        void describe(const std::vector<Insert>& chain, bool bypass, GroupId output) {
            const auto& groups = mixer.state.view.project->groups;
            const auto bus = std::ranges::find(groups, output, &Group::id);
            const auto& tracks = mixer.state.view.project->tracks;
            const auto parent = std::ranges::find(tracks, TrackId{output.value}, &Track::id);
            target = output;
            route.show(bus != groups.end() ? juce::String(bus->name) : parent != tracks.end() ? juce::String(parent->name) : juce::String("Master"),
                       bus != groups.end() || parent != tracks.end());
            const auto enabled = std::ranges::count_if(chain, [](const auto& item) { return !item.bypass; });
            inserts = "FX   " + juce::String(static_cast<int>(enabled)) + " / " + juce::String(static_cast<int>(chain.size()));
            fx.setButtonText(chain.empty() ? juce::String("FX") : inserts);
            fx.show(chain, bypass);
            has_effects = !chain.empty() || bypass;
            power.show(id.value || is_group ? name.getTitle() : juce::String("Master"), chain, bypass);
            place_fx();
        }

        // The lamp takes its place beside FX only on a channel that has effects.
        void place_fx() {
            auto row = fx_row;
            power.setBounds(row.removeFromLeft(20));
            fx.setBounds(power.isVisible() ? row.withTrimmedLeft(2) : fx_row);
        }

        void resized() override {
            auto area = getLocalBounds().reduced(4, 5);
            automated.setBounds(getWidth() - 24, 6, 20, 17);
            polarity.setBounds(4, 6, 27, 17);
            area.removeFromTop(19);
            name.setBounds(area.removeFromTop(26));
            area.removeFromTop(3);
            instrument.setBounds(area.removeFromTop(24));
            area.removeFromTop(3);
            fx_row = area.removeFromTop(24);
            place_fx();
            if (mix_sound.isVisible())
                mix_sound.setBounds(instrument.getBounds().removeFromBottom(VariantSwitch::height));
            auto output = area.removeFromTop(22).withHeight(20);
            if (sound_line) {
                const auto line = area.removeFromTop(sound_height).withHeight(VariantSwitch::height);
                if (sound.several()) sound.setBounds(line);
            }
            // A strip without room for the line shows the switch in place of the output, which the signal path has too.
            covers_output = sound.several() && !sound_line;
            if (covers_output) sound.setBounds(output.withSizeKeepingCentre(output.getWidth(), VariantSwitch::height));
            route.setBounds(output);
            show_controls();
            auto switches = area.removeFromTop(26);
            mute.setBounds(switches.removeFromLeft(switches.getWidth() / 2).reduced(1, 0));
            solo.setBounds(switches.reduced(1, 0));
            send_area = area.removeFromTop(send_lines * SendRow::strip_height);
            if (send_lines) area.removeFromTop(3);
            place_sends();
            // A short strip has no room for the fader: the volume becomes a knob beside the pan knob.
            set_compact(area.getHeight() - 47 - 22 < compact_below);
            if (compact) {
                auto knobs = area.removeFromTop(58);
                pan_label = knobs.removeFromTop(11);
                const bool panning = !is_group && id.value != 0;
                auto volume = panning ? knobs.removeFromRight(knobs.getWidth() / 2) : knobs;
                gain_label = volume.withHeight(11).translated(0, -11);
                gain.setBounds(volume.withSizeKeepingCentre(std::min(volume.getWidth(), 56), 46));
                if (panning) pan.setBounds(knobs.withSizeKeepingCentre(std::min(knobs.getWidth(), 56), 46));
                peak_label = area.removeFromTop(22);
                meters = {};
                return;
            }
            gain_label = {};
            auto pan_row = area.removeFromTop(47);
            pan_label = pan_row.removeFromTop(11);
            pan.setBounds(pan_row.withSizeKeepingCentre(std::min(pan_row.getWidth(), 82), 34));
            peak_label = area.removeFromTop(22);
            gain.setBounds(area);
            meters = area.withTrimmedLeft(43).withTrimmedBottom(24).reduced(0, 8);
        }

        bool is_compact() const noexcept { return compact; }

        // Lines for sends that a strip of this height can hold. The fader keeps its room, or the knobs of a short strip.
        static int room_for_sends(int height) {
            const auto below = height - 10 - 147 - 3;
            const bool knobs = below - 47 - 22 < compact_below;
            return std::max(0, (knobs ? below - 58 - 22 : below - 47 - 22 - compact_below - 60) / SendRow::strip_height);
        }
        // The line of the sound switch, which every strip leaves free as soon as one of them needs it.
        static constexpr int sound_height = 17;
        static bool room_for_sound(int height) { return height - 10 - 147 - sound_height >= 58 + 22; }
        bool has_sounds() const { return sound.several(); }
        void set_lines(int lines, bool with_sound) {
            const auto several = std::pair{sound.several(), mix_sound.several()};
            if (send_lines == lines && sound_line == with_sound && placed == several) return;
            send_lines = lines;
            sound_line = with_sound;
            placed = several;
            resized();
            repaint();
        }

        void paint(juce::Graphics& g) override {
            const auto& p = mixer.theme.colors;
            const bool master_strip = !id.value && !is_group;
            const auto hue = master_strip ? p.accent : is_group ? p.focus : track_colour(id.value);
            g.fillAll(p.panel.interpolatedWith(hue, name.getToggleState() ? 0.19f : master_strip || is_group ? 0.09f : 0.0f));
            g.setColour(p.line);
            g.drawVerticalLine(getWidth() - 1, 0, static_cast<float>(getHeight()));
            g.setColour(hue);
            g.fillRect(0, 0, getWidth() - 1, 4);
            const auto line = [&](const juce::String& value, int y, juce::Colour ink) {
                text(g, value, {4, y, getWidth() - 8, 20}, ink, 12, true, juce::Justification::centred);
            };
            if (is_group) line("BUS", 4, p.muted);
            else if (!master_strip) text(g, juce::String(static_cast<juce::int64>(id.value)), {32, 4, getWidth() - 64, 20},
                      p.muted, 12, true, juce::Justification::centred);
            if (master_strip) line("Master", 27, p.ink);
            if (mix_sound.isVisible()) text(g, "WHOLE MIX", instrument.getBounds().withHeight(10), p.muted, 10, true, juce::Justification::centred);
            if (!is_group && pan.isVisible() && (pan_lane || revealed))
                text(g, pan_lane ? "A " + pan.getTextFromValue(automation_value(*pan_lane, playhead) / 10.0) : juce::String("PAN"), compact ? pan_label.withTrimmedRight(pan_label.getWidth() / 2) : pan_label,
                     pan_lane ? p.accent : p.muted, 10, true, juce::Justification::centred);
            if (compact && revealed) text(g, "VOL", gain_label, p.muted, 10, true, juce::Justification::centred);
            if (hidden_sends) text(g, "+" + juce::String(hidden_sends) + (hidden_sends == 1 ? " SEND" : " SENDS"),
                                   send_area.withTop(send_area.getBottom() - SendRow::strip_height), p.muted, 10, true, juce::Justification::centred);
            const auto high_water = std::max(held.left, held.right);
            const bool overload = reading.clipping || high_water > 1.0f;
            if (gain_lane && !compact && (is_group || master_strip)) {
                const auto level = automation_value(*gain_lane, playhead) / 100.0;
                text(g, "AUTO", pan_label, p.muted, 10, true, juce::Justification::centred);
                text(g, level < min_gain / 100.0 ? juce::String("-inf dB") : juce::String(level, 1) + " dB",
                     pan_label.translated(0, 14).withHeight(18), p.accent, 13, true, juce::Justification::centred);
            }
            line(overload ? "CLIP" : high_water > 0.001f ? juce::String(20 * std::log10(high_water), 1) + " dB" : juce::String(),
                 peak_label.getY(), overload ? p.danger : p.muted);
            const auto display = [&](float level, float high, juce::Rectangle<int> r) {
                const auto db = level > 0 ? 20 * std::log10(level) : -60.0f;
                const auto height = static_cast<int>(std::lround(
                    std::clamp((db + 60) / 60, 0.0f, 1.0f) * static_cast<float>(r.getHeight())));
                g.setColour(p.well);
                g.fillRect(r);
                g.setColour(level > 1 ? p.danger : db > -6 ? p.focus : p.meter);
                const auto top = r.getY();
                const auto bottom = r.getBottom();
                g.fillRect(r.removeFromBottom(height));
                if (high > 0.001f) {
                    const auto y = top + static_cast<int>(std::clamp(-std::log10(high) / 3.0f, 0.0f, 1.0f) *
                                                         static_cast<float>(bottom - top));
                    g.setColour(high > 1 ? p.danger : p.ink);
                    g.fillRect(r.getX(), y, r.getWidth(), 2);
                }
            };
            if (meters.isEmpty()) return;
            auto box = meters;
            auto scale = box.removeFromRight(18);
            scale.removeFromBottom(15);
            for (const int db : {0, -6, -12, -18, -24, -36, -48, -60}) {
                const auto y = scale.getY() - db * scale.getHeight() / 60;
                text(g, juce::String(db), {scale.getX(), y - 6, 18, 12}, p.muted, 11, false, juce::Justification::centred);
            }
            auto labels = box.removeFromBottom(15);
            const auto meter_width = box.getWidth() / 2;
            display(reading.peak.left, held.left, box.removeFromLeft(meter_width).reduced(2, 0));
            display(reading.peak.right, held.right, box.reduced(2, 0));
            text(g, "L", labels.removeFromLeft(meter_width), p.muted, 10, false, juce::Justification::centred);
            text(g, "R", labels, p.muted, 10, false, juce::Justification::centred);

        }

        // How much CPU a button's devices use, as a line along its lower edge.
        void paint_load(juce::Graphics& g, const juce::Button& button, const std::optional<float>& share) const {
            // At rest only a device that takes much of the time shows it.
            if (!share || !button.isVisible() || (!revealed && *share < 0.5f)) return;
            const auto& colors = mixer.theme.colors;
            // Below the descenders of the text.
            const auto line = button.getBounds().toFloat().reduced(6.0f, 1.0f).removeFromBottom(2.0f);
            g.setColour(colors.well);
            g.fillRoundedRectangle(line, 1.0f);
            g.setColour(load_colour(colors, *share));
            g.fillRoundedRectangle(line.withWidth(std::max(2.0f, line.getWidth() * std::min(1.0f, *share))), 1.0f);
        }

        // The volume lane at the playhead, on the scale of the fader.
        void paintOverChildren(juce::Graphics& g) override {
            paint_load(g, instrument, instrument_load);
            paint_load(g, fx, fx_load);
            if (!gain_lane || compact) return;
            const auto y = static_cast<float>(gain.getY()) + gain.getPositionOfValue(automation_value(*gain_lane, playhead) / 100.0);
            juce::Path arrow;
            arrow.addTriangle(2.0f, y - 5.0f, 2.0f, y + 5.0f, 10.0f, y);
            g.setColour(mixer.theme.colors.accent);
            g.fillPath(arrow);
        }

        void tick(const Transport& transport) {
            playhead = transport.position();
            reading = transport.meter(id, group);
            show_load(transport);
            const auto now = juce::Time::getMillisecondCounterHiRes();
            const auto hold = [now](float level, float& peak, double& until) {
                if (level >= peak || now >= until) {
                    peak = level;
                    until = now + 750.0;
                }
            };
            hold(reading.peak.left, held.left, left_until);
            hold(reading.peak.right, held.right, right_until);
            repaint();
        }

        // What a strip hides at rest keeps its place, so that nothing moves under the mouse.
        void show_controls() {
            const auto& always = mixer.always;
            const bool usual = id.value == 0 && !is_group;
            const bool reveal = complete || isMouseOverOrDragging(true) || hasKeyboardFocus(true) || name.getToggleState();
            const bool changed = std::exchange(revealed, reveal) != reveal;
            fx.setVisible(reveal || always.effects || has_effects);
            route.setVisible(!usual && !covers_output && (reveal || always.output || target.value));
            if (!usual && !is_group) polarity.setVisible(reveal || always.polarity || polarity.getToggleState());
            style();
            if (changed) repaint();
        }
        void lookAndFeelChanged() override { style(); }
        void focusOfChildComponentChanged(FocusChangeType) override { show_controls(); }

        const TrackId id;
        const GroupId group;

    private:
        // Sees the mouse over the strip and its controls. It is apart from the strip, which would hear its own events twice.
        struct Watch final : juce::MouseListener {
            explicit Watch(Strip& owner) : strip(owner) {}
            void mouseEnter(const juce::MouseEvent&) override { strip.show_controls(); }
            void mouseExit(const juce::MouseEvent&) override { strip.show_controls(); }
            void mouseUp(const juce::MouseEvent& e) override {
                strip.show_controls();
                if (e.mods.isPopupMenu() && heads(e) && e.mouseWasClicked() && !strip.complete) strip.mixer.channel_menu(strip.channel(), strip);
            }
            void mouseDoubleClick(const juce::MouseEvent& e) override {
                if (!e.mods.isPopupMenu() && heads(e) && !strip.complete && strip.mixer.open_channel) strip.mixer.open_channel(strip.channel());
            }
            // The name and the free places of the strip, but no other control.
            bool heads(const juce::MouseEvent& e) const { return e.eventComponent == &strip || e.eventComponent == &strip.name; }
            Strip& strip;
        } watch{*this};
        std::uint64_t channel() const { return is_group ? group.value : id.value; }

        // At rest the captions are plain text. The colors of a theme are not copied before they change.
        void style() {
            const auto& p = mixer.theme.colors;
            const auto paint = [](auto& control, int role, juce::Colour colour) {
                if (!control.isColourSpecified(role) || control.findColour(role) != colour) control.setColour(role, colour);
            };
            const auto clear = juce::Colours::transparentBlack;
            for (auto* button : {&name, &automated}) {
                paint(*button, juce::TextButton::buttonColourId, clear);
                paint(*button, juce::TextButton::buttonOnColourId, clear);
            }
            paint(name, juce::TextButton::textColourOnId, p.ink);
            paint(automated, juce::TextButton::textColourOnId, p.accent);
            paint(instrument, juce::TextButton::buttonColourId, revealed ? p.grid : clear);
            paint(instrument, juce::TextButton::textColourOffId, revealed ? p.ink : p.muted);
            // The lamp beside it says that the chain plays.
            paint(fx, juce::TextButton::buttonOnColourId, p.grid);
            paint(fx, juce::TextButton::textColourOnId, p.ink);
            for (auto* knob : {&gain, &pan}) {
                if (knob == &gain && !compact) {
                    for (const int role : {juce::Slider::textBoxTextColourId, juce::Slider::textBoxBackgroundColourId, juce::Slider::textBoxOutlineColourId})
                        if (knob->isColourSpecified(role)) knob->removeColour(role);
                    continue;
                }
                const bool usual = knob == &pan && !pan_lane && pan.getValue() == 0 && !mixer.always.pan;
                paint(*knob, juce::Slider::textBoxTextColourId, revealed || !usual ? p.ink : clear);
                paint(*knob, juce::Slider::textBoxBackgroundColourId, revealed ? p.well : clear);
                paint(*knob, juce::Slider::textBoxOutlineColourId, revealed ? p.line : clear);
            }
        }

        Mixer& mixer;
        const bool is_group, complete;
        bool revealed{}, has_effects{};
        GroupId target{}; // The group or parent track that this channel plays into, or none for the master.
        RouteLink route;
        SoundSwitch sound;
        SoundSwitch mix_sound{mixer.theme, std::nullopt}; // On the master strip only.
        std::pair<bool, bool> placed{};
        bool sound_line{}, covers_output{};
        ChainButton fx{mixer.theme};
        ChainPower power{mixer.theme};
        juce::Rectangle<int> fx_row;
        juce::TextButton name, instrument, mute{"M"}, solo{"S"}, automated{"A"};
        LampButton polarity;
        juce::Slider gain{juce::Slider::LinearVertical, juce::Slider::TextBoxBelow},
            pan{juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxRight};
        std::optional<Revision> gain_gesture, pan_gesture;
        bool cancelled{};
        juce::Rectangle<int> meters, peak_label, pan_label, gain_label;
        static constexpr int compact_below = 96;
        bool compact{};

        void set_compact(bool value) {
            if (compact == value) return;
            compact = value;
            const auto rotary = [](juce::Slider& knob) {
                knob.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
                knob.setMouseDragSensitivity(160);
            };
            gain.updateText();
            if (compact) {
                gain.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
                rotary(gain);
                gain.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 46, 16);
                gain.setTooltip("Volume. Drag up or down, double-click for 0 dB.");
                pan.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 42, 16);
            } else {
                gain.setSliderStyle(juce::Slider::LinearVertical);
                gain.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 84, 23);
                gain.setTooltip({});
                pan.setTextBoxStyle(juce::Slider::TextBoxRight, false, 42, 20);
            }
        }
        juce::String inserts;
        std::vector<std::unique_ptr<SendRow>> sends;
        std::size_t send_count{};
        int send_lines{}, hidden_sends{};
        juce::Rectangle<int> send_area;

        // Without room for every send, the last line counts the others. The signal path shows them all.
        void place_sends() {
            const auto count = static_cast<int>(send_count);
            const auto shown = count <= send_lines ? count : std::max(0, send_lines - 1);
            hidden_sends = send_lines ? count - shown : 0;
            for (std::size_t i = 0; i < sends.size(); ++i) {
                sends[i]->setVisible(static_cast<int>(i) < shown);
                sends[i]->setBounds(send_area.withHeight(SendRow::strip_height).translated(0, static_cast<int>(i) * SendRow::strip_height));
            }
        }
        std::optional<Automation> gain_lane, pan_lane;
        Tick playhead{};
        Transport::MeterReading reading{};
        StereoLevel held{};
        std::optional<float> instrument_load, fx_load; // Average shares. The effects are added up.
        double left_until{}, right_until{};

        void show_load(const Transport& transport) {
            const auto channel = is_group ? group.value : id.value;
            const auto own = channel && !is_group ? transport.load(channel, {}) : std::nullopt;
            instrument_load = own ? std::optional(own->average) : std::nullopt;
            instrument.setTooltip(own ? instrument.getButtonText() + "  /  " + load_tooltip(*own) : juce::String());
            fx_load.reset();
            if (const auto* chain = find_chain(*mixer.state.view.project, channel))
                for (const auto& insert : *chain)
                    if (const auto load = transport.load(channel, insert.id)) fx_load = fx_load.value_or(0.0f) + load->average;
            fx.setTooltip(juce::String(fx.bypassed ? "Open the FX chain. All its effects are bypassed" : "Open the FX chain") +
                          (fx_load ? "  /  CPU: " + load_text(*fx_load) + " of the time available" : juce::String()));
        }

        void bind(juce::Slider& slider, std::optional<Revision>& gesture, auto command) {
            slider.onDragStart = [this, &gesture] {
                gesture = mixer.state.view.revision;
                cancelled = false;
            };
            // A drag is heard at once and commits one transaction at the end.
            slider.onValueChange = [this, &slider, &gesture, command] {
                const Command edit = command(slider.getValue());
                if (!gesture) mixer.commit(edit, mixer.state.view.revision);
                else if (!cancelled && mixer.preview) mixer.preview(&edit);
            };
            slider.onDragEnd = [this, &slider, &gesture, command] {
                if (!gesture) return;
                const auto base = *gesture;
                gesture.reset();
                if (cancelled) mixer.refresh();
                else mixer.commit(command(slider.getValue()), base);
                if (mixer.preview) mixer.preview(nullptr);
            };
        }
    };

public:
    // UX-011: every setting of one channel, for a window. The strip, the output and sends, and the whole FX chain.
    class Channel final : public juce::Component {
    public:
        Channel(Mixer& owner, std::uint64_t id) : channel(id), chain(owner.state, owner.theme), mixer(owner),
            strip(owner, owner.is_group(id) ? TrackId{} : TrackId{id}, owner.is_group(id) ? GroupId{id} : GroupId{}, true), routing(owner.state, owner.theme, TrackId{id}) {
            addAndMakeVisible(strip);
            const bool track = id && !owner.is_group(id);
            routing.apply = [this](Command command, Revision base) { mixer.commit(std::move(command), base); };
            routing.preview = [this](const Command* command) { if (mixer.preview) mixer.preview(command); };
            addChildComponent(routing);
            routing.setVisible(track);
            addAndMakeVisible(chain);
            chain.show(id);
            for (auto* button : {&rename, &input, &roles}) { addChildComponent(button); button->setVisible(track); }
            for (auto* button : {&automation, &sound}) addAndMakeVisible(button);
            rename.onClick = [this] { mixer.rename_track(TrackId{channel}); };
            input.onClick = [this] { if (mixer.choose_input) mixer.choose_input(TrackId{channel}, input); };
            input.setTooltip("The audio input that this track records, and its monitoring");
            roles.onClick = [this] { if (mixer.show_roles) mixer.show_roles(TrackId{channel}); };
            automation.onClick = [this] { if (mixer.show_automation) mixer.show_automation(channel); };
            sound.onClick = [this] { mixer.try_sound(channel); };
            sound.setTooltip("Try another sound for this channel, with its fader, effects and automation. What you hear now stays as it is, and you go on with a copy.");
            setSize(strip_width + chain.getWidth(), button_height + (track ? routing_height : 0) + chain.getHeight());
        }
        // Returns false once the channel no longer exists.
        bool refresh() {
            const auto& project = *mixer.state.view.project;
            if (mixer.is_group(channel)) strip.refresh_group(*std::ranges::find(project.groups, GroupId{channel}, &Group::id));
            else if (!channel) strip.refresh(nullptr, project.master_gain);
            else if (const auto track = std::ranges::find(project.tracks, TrackId{channel}, &Track::id); track != project.tracks.end()) {
                strip.refresh(&*track, 0);
                routing.refresh();
            } else return false;
            strip.set_lines(0, strip.has_sounds());
            return chain.refresh();
        }
        void tick(const Transport& transport) {
            strip.tick(transport);
            chain.refresh_timing();
        }
        void resized() override {
            auto area = getLocalBounds();
            strip.setBounds(area.removeFromLeft(strip_width));
            auto buttons = area.removeFromTop(button_height).reduced(10, 4);
            const auto count = rename.isVisible() ? 5 : 2;
            const auto width = buttons.getWidth() / count;
            for (auto* button : {&rename, &input, &automation, &roles, &sound})
                if (button->isVisible()) button->setBounds(buttons.removeFromLeft(width).reduced(2, 0));
            if (routing.isVisible()) routing.setBounds(area.removeFromTop(routing_height));
            chain.setBounds(area);
        }
        void paint(juce::Graphics& g) override { g.fillAll(mixer.theme.colors.panel); }

        const std::uint64_t channel;
        FxChain chain;

    private:
        static constexpr int strip_width = 112, button_height = 36, routing_height = 136;
        Mixer& mixer;
        Strip strip;
        SignalPath routing;
        juce::TextButton rename{"Rename..."}, input{"Input..."}, automation{"Automation"}, roles{"Roles..."}, sound{"New Sound"};
    };

    void set_always(AlwaysShown value) {
        always = value;
        for (const auto* bank : {&strips, &groups}) for (const auto& strip : *bank) strip->show_controls();
        master.show_controls();
    }
    AlwaysShown always_shown() const { return always; }

    Mixer(WorkspaceState& workspace, Theme& appearance) : state(workspace), theme(appearance) {
        setTitle("Mixer");
        scroll.setTitle("Mixer tracks");
        addAndMakeVisible(scroll);
        scroll.setViewedComponent(&channels, false);
        scroll.setScrollBarsShown(false, true, false, true);
        addAndMakeVisible(master);
        group_scroll.setTitle("Mixer groups");
        addChildComponent(group_scroll);
        group_scroll.setViewedComponent(&buses, false);
        group_scroll.setScrollBarsShown(false, true, false, true);
        addAndMakeVisible(path);
        path.apply = [this](Command command, Revision base) { commit(std::move(command), base); };
        path.changed = [this] { refresh(); };
        path.preview = [this](const Command* command) { if (preview) preview(command); };
    }

    void refresh() {
        const auto& project = *state.view.project;
        if (!std::ranges::equal(strips, project.tracks, [](const auto& strip, const Track& track) {
                return strip->id == track.id;
            })) {
            strips.clear();
            strips.reserve(project.tracks.size());
            for (const auto& track : project.tracks) {
                auto& strip = strips.emplace_back(std::make_unique<Strip>(*this, track.id));
                channels.addAndMakeVisible(*strip);
                strip->sendLookAndFeelChange();
            }
            resized();
        }
        path.refresh();
        for (std::size_t i = 0; i < strips.size(); ++i) strips[i]->refresh(&project.tracks[i], 0);
        master.refresh(nullptr, project.master_gain);
        if (!std::ranges::equal(groups, project.groups, [](const auto& strip, const Group& group) { return strip->group == group.id; })) {
            // Keep the strips of the groups that remain, so that an edit by another client does not end a drag.
            std::vector<std::unique_ptr<Strip>> next;
            next.reserve(project.groups.size());
            for (const auto& group : project.groups) {
                const auto kept = std::ranges::find_if(groups, [&](const auto& strip) { return strip && strip->group == group.id; });
                if (kept != groups.end()) { next.push_back(std::move(*kept)); continue; }
                auto& strip = next.emplace_back(std::make_unique<Strip>(*this, TrackId{}, group.id));
                buses.addAndMakeVisible(*strip);
                strip->sendLookAndFeelChange();
            }
            groups = std::move(next);
        }
        for (std::size_t i = 0; i < groups.size(); ++i) groups[i]->refresh_group(project.groups[i]);
        resized();
        const auto chosen = path.group();
        if (chosen != inspected && chosen.value) reveal(chosen);
        inspected = chosen;
    }

    // Shows the strip of a group or of a parent track, which share one space of IDs, and selects it.
    void go_to(GroupId destination) {
        if (std::ranges::any_of(groups, [&](const auto& strip) { return strip->group == destination; })) {
            path.inspect(destination);
            reveal(destination);
            return;
        }
        const auto parent = std::ranges::find_if(strips, [&](const auto& strip) { return strip->id.value == destination.value; });
        if (parent == strips.end()) return;
        const auto index = static_cast<int>(parent - strips.begin());
        path.follow_track();
        state.selection.choose((*parent)->id, {}, false);
        state.selection.piano = false;
        show_strip(scroll, index);
        state.publish();
    }

    // A docked mixer hides the signal path inspector until it is tall enough to show it whole.
    void set_docked(bool value) {
        if (docked == value) return;
        docked = value;
        resized();
    }

    void resized() override {
        auto area = getLocalBounds();
        const bool inspect = !docked || getHeight() >= 470;
        path.setVisible(inspect);
        const int inspector = inspect ? std::clamp(getWidth() / 5, 296, 336) : 0;
        const int available = std::max(0, getWidth() - inspector);
        const int bank = std::max(1, available / 94);
        width = std::max(94, available / bank);
        // Master leads the bank, as in a console mixer. The pinned group stays at the right edge.
        if (inspect) path.setBounds(area.removeFromLeft(getWidth() - width * bank));
        else area.removeFromLeft(getWidth() - width * bank);
        master.setBounds(area.removeFromLeft(width).withTrimmedBottom(scroll.getScrollBarThickness()));
        // Groups keep a section of their own at the right edge. It yields to the tracks only when both do not fit, and
        // then holds at least half of the bank, or every group if that is less.
        const int room = bank - 1;
        const int count = static_cast<int>(groups.size());
        const int shown = std::min({count, room, std::max(room - static_cast<int>(strips.size()), (room + 1) / 2)});
        group_scroll.setVisible(shown > 0);
        group_scroll.setBounds(area.removeFromRight(shown * width));
        scroll.setBounds(area);
        const auto height = std::max(0, area.getHeight() - scroll.getScrollBarThickness());
        const auto length = static_cast<int>(strips.size()) * width;
        channels.setSize(std::max(length, area.getWidth()), height);
        // Every strip keeps the same lines for sends, so that the faders stay level.
        std::size_t sends = 0;
        for (const auto& track : state.view.project->tracks) sends = std::max(sends, track.sends.size());
        const auto several = [](const auto& strip) { return strip->has_sounds(); };
        const bool sound = Strip::room_for_sound(height) &&
                           (master.has_sounds() || std::ranges::any_of(strips, several) || std::ranges::any_of(groups, several));
        const auto lines = std::min(static_cast<int>(sends), Strip::room_for_sends(height - (sound ? Strip::sound_height : 0)));
        for (std::size_t i = 0; i < strips.size(); ++i) {
            strips[i]->set_lines(lines, sound);
            strips[i]->setBounds(static_cast<int>(i) * width, 0, width, height);
        }
        buses.setSize(count * width, height);
        for (int i = 0; i < count; ++i) {
            groups[static_cast<std::size_t>(i)]->set_lines(lines, sound);
            groups[static_cast<std::size_t>(i)]->setBounds(i * width, 0, width, height);
        }
        master.set_lines(lines, sound);
    }

    void paint(juce::Graphics& g) override { g.fillAll(theme.colors.backdrop); }

    void tick(const Transport& transport) {
        const auto update = [&](const juce::Viewport& view, const auto& bank) {
            const auto visible = view.getViewArea();
            const auto first = static_cast<std::size_t>(std::max(0, visible.getX()) / width);
            const auto last = static_cast<std::size_t>(std::max(0, visible.getRight()) / width + 1);
            for (std::size_t i = first; i < std::min(last, bank.size()); ++i) bank[i]->tick(transport);
        };
        update(scroll, strips);
        if (group_scroll.isVisible()) update(group_scroll, groups);
        master.tick(transport);
    }

    // VARIANT-002: the sound of a channel, or of the whole mix without one. Each gesture is one of the variants.* operations.
    using SoundPlace = std::optional<std::uint64_t>;
    std::optional<SoundPlace> hearing_original; // While O is held. Set by the owner, which plays it.

    static std::vector<std::uint64_t> covered(const SoundPlace& place) { return place ? std::vector{*place} : std::vector<std::uint64_t>{}; }
    // What the keys work on: the channel that is selected here.
    std::uint64_t chosen_channel() const {
        if (path.group().value) return path.group().value;
        const auto& tracks = state.view.project->tracks;
        return std::ranges::find(tracks, state.selection.track, &Track::id) == tracks.end() ? 0 : state.selection.track.value;
    }
    void try_sound(const SoundPlace& place) {
        perform([&] {
            // A mix of several variants has no name of its own to come back to, so it gets one before the copy.
            const bool kept = !place && mixed_sounds(*state.view.project);
            std::vector<Command> commands(kept ? 2 : 1, TrySound{covered(place), {}});
            const auto created = state.commit(commands, state.view.revision);
            const auto& variants = state.view.project->part_variants;
            const auto name = [&](std::size_t back) { return juce::String::fromUTF8(variants[variants.size() - back].name.c_str()); };
            if (notice) notice("New sound  /  " + name(1) + (kept ? "  /  What played is kept as " + name(2) : "  /  The one before stays as it was"));
        });
    }
    void choose_sound(const SoundPlace& place, VariantId variant) {
        perform([&] {
            const Command command = SelectSound{covered(place), variant};
            // Consecutive switches of one place are one undo step.
            const HistoryStep step{((place ? *place + 1 : 0) * 1099511628211ULL) | (1ULL << 63) | (1ULL << 62), "Change Sound"};
            state.commit_result(std::span(&command, 1), state.view.revision, {}, &step);
            if (notice) notice("Sound  /  " + sound_name(variant));
        });
    }
    void step_sound(bool backwards) {
        const auto channel = chosen_channel();
        const auto choice = sound_choice(*state.view.project, channel);
        if (!choice.several()) { if (report) report("This channel has only one sound. V tries another."); return; }
        const auto count = choice.offered.size();
        choose_sound(channel, choice.offered[(choice.index() + (backwards ? count - 1 : 1)) % count]);
    }
    juce::String sound_name(VariantId id) const { return juce::String::fromUTF8(variant_name(*state.view.project, id).c_str()); }
    juce::PopupMenu sound_menu(const SoundPlace& place, const VariantChoice& choice) {
        juce::PopupMenu m;
        const auto act = [this, revision = state.view.revision, generation = state.generation](auto action) {
            return [guard = juce::Component::SafePointer<Mixer>(this), revision, generation, action] {
                if (guard && guard->state.generation == generation && guard->state.view.revision == revision) action(*guard);
            };
        };
        for (const auto id : choice.offered)
            m.addItem(sound_name(id), true, choice.active == id, act([place, id](Mixer& view) { view.choose_sound(place, id); }));
        m.addSeparator();
        if (choice.several()) {
            juce::PopupMenu beside;
            for (const auto id : choice.offered)
                if (choice.active != id) beside.addItem(sound_name(id), act([place, id, now = choice.active](Mixer& view) {
                    if (view.compare) view.compare(SelectSound{covered(place), id}, now ? view.sound_name(*now) : juce::String("Mixed"), view.sound_name(id));
                }));
            m.addSubMenu("Compare With", beside);
            m.addItem("Send Changes...", act([place](Mixer& view) { if (view.send_changes) view.perform([&] { view.send_changes(place); }); }));
        }
        // ADR-134: the render of a version, to hear it also when a plug-in was updated or removed.
        const auto& stored = state.view.project->kept_audio;
        if (choice.active) m.addItem(find_kept_audio(*state.view.project, *choice.active) ? "Keep Audio Again" : "Keep Audio",
                                     act([id = *choice.active](Mixer& view) { if (view.keep_audio) view.keep_audio(id); }));
        if (!stored.empty()) {
            juce::PopupMenu kept;
            for (const auto& each : stored) {
                juce::PopupMenu one;
                one.addItem("Listen", act([id = each.variant](Mixer& view) { if (view.hear_kept) view.hear_kept(id); }));
                one.addItem("Remove", act([id = each.variant](Mixer& view) {
                    view.perform([&] {
                        view.state.commit(forget_commands(*view.state.view.project, id), view.state.view.revision);
                        if (view.notice) view.notice("Kept audio removed  /  " + view.sound_name(id));
                    });
                }));
                kept.addSubMenu(sound_name(each.variant) + "  " + kept_time(each), one);
            }
            m.addSubMenu("Kept Audio", kept);
        }
        m.addItem(place ? "New Sound" : "New Mix", act([place](Mixer& view) { view.try_sound(place); }));
        if (choice.active && choice.active->value) {
            const auto id = *choice.active;
            m.addItem("Rename Variant...", act([id](Mixer& view) { view.rename_sound(id); }));
            // Of a mix that other channels play too, only the switch of the mix disposes.
            const auto& sounds = state.view.project->sounds;
            const bool shared = place && std::ranges::any_of(sounds, [&](const SoundPart& part) {
                return part.channel != *place && (part.active == id || std::ranges::find(part.versions, id, &SoundVersion::variant) != part.versions.end());
            });
            if (!shared) m.addItem("Put Away " + sound_name(id), act([place, id](Mixer& view) {
                view.perform([&] {
                    view.state.commit({SelectSound{covered(place), {}}, PutAwayVariant{id, true}});
                    if (view.notice) view.notice("Put away  /  " + view.sound_name(id));
                });
            }));
        }
        if (!choice.away.empty()) {
            juce::PopupMenu away;
            for (const auto id : choice.away) {
                juce::PopupMenu each;
                each.addItem("Bring Back", act([id](Mixer& view) { view.commit(PutAwayVariant{id, false}, view.state.view.revision); }));
                each.addItem("Remove", act([id](Mixer& view) { view.commit(RemoveVariant{id}, view.state.view.revision); }));
                away.addSubMenu(sound_name(id), each);
            }
            m.addSubMenu("Variants Put Away", away);
        }
        return m;
    }

    std::function<void(const Command&, const juce::String& now, const juce::String& other)> compare; // What plays beside another version.
    std::function<void(VariantId)> keep_audio, hear_kept; // The render of a version.
    std::function<void(const SoundPlace&)> send_changes; // What changed in the sound that plays, to other versions.
    std::function<void(TrackId)> edit_instrument;
    std::function<void(std::uint64_t)> open_fx, open_channel; // A track, a group or 0 for the master.
    std::function<void(TrackId, juce::Component&)> choose_input;
    std::function<void(TrackId)> show_roles;
    std::function<void(std::uint64_t)> show_automation; // A track, a group or 0 for the master.
    std::function<void(const juce::String&)> report;
    std::function<void(const juce::String&)> notice; // What was done, without asking for attention.
    std::function<void(const Command*)> preview; // The level being dragged, or null when the gesture ends.

private:
    AlwaysShown always;
    int width{96};
    bool docked{};
    WorkspaceState& state;
    Theme& theme;
    juce::Component channels, buses;
    juce::Viewport scroll, group_scroll;
    SignalPath path{state, theme};
    GroupId inspected{};
    Strip master{*this, {}};
    std::vector<std::unique_ptr<Strip>> strips, groups;

    bool is_group(std::uint64_t channel) const {
        return channel && std::ranges::find(state.view.project->groups, GroupId{channel}, &Group::id) != state.view.project->groups.end();
    }
    void channel_menu(std::uint64_t channel, juce::Component& at) {
        const auto& project = *state.view.project;
        juce::PopupMenu m;
        m.addItem("Channel...    Ctrl+Alt+C", static_cast<bool>(open_channel), false, [this, channel] { open_channel(channel); });
        m.addItem("FX Chain...", static_cast<bool>(open_fx), false, [this, channel] { open_fx(channel); });
        m.addSeparator();
        m.addSubMenu("Sound", sound_menu(channel, sound_choice(project, channel)));
        if (!channel) m.addSubMenu("Whole Mix", sound_menu(std::nullopt, sound_choice(project, std::nullopt)));
        m.showMenuAsync(juce::PopupMenu::Options().withMousePosition().withDeletionCheck(at));
    }
    void rename_track(TrackId id) {
        const auto found = std::ranges::find(state.view.project->tracks, id, &Track::id);
        if (found == state.view.project->tracks.end()) return;
        ask_text(*this, theme, "Rename Track", {}, "Name", juce::String::fromUTF8(found->name.c_str()),
                 [guard = juce::Component::SafePointer<Mixer>(this), id, now = found->name, generation = state.generation](const std::string& to) {
                     if (guard && guard->state.generation == generation && !to.empty() && to != now) guard->commit(RenameTrack{id, to}, guard->state.view.revision);
                 });
    }

    void connect(SoundSwitch& control) {
        const auto place = control.channel;
        control.choose = [this, place](VariantId variant) { choose_sound(place, variant); };
        control.build_menu = [this, place](const VariantChoice& choice) { return sound_menu(place, choice); };
    }
    void rename_sound(VariantId id) {
        const auto now = variant_name(*state.view.project, id);
        ask_text(*this, theme, "Rename Variant", {}, "Name", juce::String::fromUTF8(now.c_str()),
                 [guard = juce::Component::SafePointer<Mixer>(this), id, now, generation = state.generation](const std::string& to) {
                     if (guard && guard->state.generation == generation && !to.empty() && to != now)
                         guard->commit(RenameVariant{id, to}, guard->state.view.revision);
                 });
    }
    // The settings in an open plug-in window belong to the sound that is left, so they enter the project first.
    void perform(const std::function<void()>& action) {
        try { if (state.apply_editors()) action(); }
        catch (const std::exception& e) { if (report) report(error_text(e)); }
        refresh();
    }

    void reveal(GroupId id) {
        const auto found = std::ranges::find_if(groups, [&](const auto& strip) { return strip->group == id; });
        if (found != groups.end()) show_strip(group_scroll, static_cast<int>(found - groups.begin()));
    }
    void show_strip(juce::Viewport& view, int index) const {
        const auto left = index * width, right = left + width;
        const auto seen = view.getViewArea();
        if (left < seen.getX()) view.setViewPosition(left, 0);
        else if (right > seen.getRight()) view.setViewPosition(right - seen.getWidth(), 0);
    }

    void commit(Command command, Revision base) {
        try { state.commit(std::span(&command, 1), base); }
        catch (const std::exception& e) { if (report) report(error_text(e)); }
        refresh();
    }
};

} // namespace kj::ui
