#include "multiband_panel.hpp"

#include "BandDisplay.hpp"
#include "components/LampButton.hpp"
#include "inspector/KeyPanel.hpp"

#include <array>
#include <memory>
#include <vector>

namespace kj::native {
namespace {
using namespace multiband_detail;
using ui::ControlLook;

class MultibandPanel final : public ui::DevicePanel, private juce::Timer {
public:
    explicit MultibandPanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), display(theme),
          difference(theme, "DIFFERENCE", "Hear only what the bands change"),
          equal(theme, "EQUAL LOUDNESS", "Plays the result as loud as the input, for a fair comparison"),
          solo(theme, "SOLO", "Hear only the frequency range of this band, after the effect"),
          key(theme, "HEAR KEY", "Hear what the detector of this band hears") {
        setTitle("Multiband Dynamics panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        frame(0, 0, width, tabs_y - gap, "Multiband Dynamics");
        captions.push_back({nullptr, "Slope", {200, 2, 40, 22}});
        place("slope", {240, 2, 110, 22});
        captions.push_back({nullptr, "Look-ahead", {358, 2, 66, 22}});
        place("lookahead", {426, 2, 84, 22});
        lamp(difference, {width - 8 - 126 - 4 - 98, 2, 98, 22}, "Listen to difference", [this] { toggle("difference", difference); });
        lamp(equal, {width - 8 - 126, 2, 126, 22}, "Equal loudness", [this] { toggle("equal-loudness", equal); });
        addAndMakeVisible(display);
        display.setBounds(8, 33, width - 16, display_height);

        int x = 0;
        for (std::size_t b = 0; b < bands; ++b) {
            auto& tab = *(tabs[b] = std::make_unique<ui::LampButton>(theme, "BAND " + juce::String(b + 1), "Shows the controls of this band"));
            lamp(tab, {x, tabs_y, 82, 24}, "Show band " + juce::String(b + 1), [this, b] { choose(b); });
            x += 86;
        }
        x = width;
        const auto right = [&](juce::Component& item, int w) {
            x -= w;
            const juce::Rectangle<int> area(x, tabs_y, w, 24);
            x -= 4;
            return std::pair<juce::Component&, juce::Rectangle<int>>(item, area);
        };
        const auto button = [&](juce::TextButton& item, int w, const juce::String& help, std::function<void()> action) {
            item.setBounds(right(item, w).second);
            item.setTooltip(help);
            item.setTitle(item.getButtonText() + " band");
            item.onClick = std::move(action);
            addAndMakeVisible(item);
        };
        button(remove_button, 74, "Switches this band off", [this] { remove(selected); });
        button(split_button, 60, "Divides this band in two at its middle", [this] { split(selected, middle(value(low), value(high))); });
        button(add_button, 56, "Adds a band in the largest free space", [this] { add_in_largest_gap(); });
        x -= 8;
        lamp(key, right(key, 92).second, "Hear the key of the band", [this] { listen_to_band("key", key); });
        lamp(solo, right(solo, 66).second, "Solo the band", [this] { listen_to_band("solo", solo); });

        // One set of controls per band at the same place. Only the chosen band shows its own.
        for (std::size_t b = 0; b < bands; ++b) {
            group = static_cast<int>(b);
            led(b, on, "On", 6, first);
            knob(b, low, "Low", 62, first);
            knob(b, high, "High", 62 + cell, first);
            knob(b, band_output, "Output", 62 + 2 * cell, first);
            for (int i = 0; i < 3; ++i) {
                static constexpr std::array names{"Threshold", "Range", "Ratio"};
                knob(b, static_cast<Field>(above_threshold + static_cast<std::size_t>(i)), names[static_cast<std::size_t>(i)], above_x + 20 + i * cell, first);
                knob(b, static_cast<Field>(below_threshold + static_cast<std::size_t>(i)), names[static_cast<std::size_t>(i)], below_x + 20 + i * cell, first);
            }
            knob(b, attack, "Attack", 2, second);
            knob(b, release, "Release", 2 + cell, second);
            menu(b, target, "Target", {times + gap + 12, second + 44, 104, 22});
            menu(b, multiband_detail::key, "Listens to", {times + gap + 12, second + 87, 104, 22});
        }
        group = -1;
        band_frame = frames.panels.size();
        frame(0, first, above_x - gap, row, "Band 1");
        frame(above_x, first, below_x - gap - above_x, row, "Above the threshold");
        frame(below_x, first, width - below_x, row, "Below the threshold");
        frame(0, second, times, row, "Time");
        frame(times + gap, second, detector, row, "Detector");
        if (host.key) {
            addAndMakeVisible(*host.key);
            host.key->setBounds(times + gap + 124, second + 14, detector - 126, ui::KeyPanel::height);
        }
        x = times + detector + 2 * gap;
        const auto all = x;
        for (const auto& [id, name] : {std::pair{"knee", "Knee"}, {"link", "Link"}, {"mix", "Mix"}, {"output", "Output"}}) global_knob(id, name, std::exchange(x, x + cell - 12));
        frame(all, second, 4 * (cell - 12) + 8, row, "All bands");
        adjust_frame(all + 4 * (cell - 12) + 8 + gap);

        display.select = [this](std::size_t band) { choose(band); };
        display.preview = [this](const Edits& edits) { preview(edits); };
        display.commit = [this](const Edits& edits) { commit(edits); };
        display.cancel = [this] { cancel(); };
        display.add = [this](double from, double to) { invoke("add-band", {{"low", from}, {"high", to}}); };
        display.split = [this](std::size_t band, double frequency) { split(band, frequency); };
        display.remove = [this](std::size_t band) { remove(band); };
        setSize(width, second + row);
        frames.setBounds(getLocalBounds());
        choose(0);
        show_listening();
        startTimerHz(30);
    }
    ~MultibandPanel() override { display.abandon(); }

    void show(const DeviceState& next) override {
        const auto before = saved;
        saved = values = numbers(next);
        // A band that just appeared is the one to work on. A band that left hands over to its neighbor.
        std::size_t chosen = selected;
        if (shown)
            for (std::size_t b = 0; b < bands; ++b) if (values[at(b, on)] != 0 && before[at(b, on)] == 0) chosen = b;
        if (values[at(chosen, on)] == 0 && (!shown || before[at(chosen, on)] != 0))
            for (std::size_t b = bands; b-- > 0;) if (values[at(b, on)] != 0) chosen = b;
        shown = true;
        choose(chosen);
        show_listening();
    }
    void hear(std::string_view parameter, const ParameterValue& changed) override {
        const auto list = parameters();
        const auto found = std::ranges::find(list, parameter, &ParameterDescriptor::id);
        if (found == list.end()) return;
        values[static_cast<std::size_t>(found - list.begin())] = number(changed);
        update();
    }
    void measured(std::span<const ReadingFeed::Values> entries) override {
        std::array<float, bands> changes{};
        for (std::size_t b = 0; b < bands; ++b) {
            float level = -100, cut = 0, boost = 0;
            for (const auto& entry : entries) {
                level = std::max(level, entry[b * per_band + read_level]);
                cut = std::max(cut, entry[b * per_band + read_cut]);
                boost = std::max(boost, entry[b * per_band + read_boost]);
            }
            levels[b] = std::max(level, levels[b] - 0.4f * static_cast<float>(entries.size()));
            changes[b] = cut > boost ? -cut : boost;
        }
        display.move(changes);
        rested = 0;
        // The outer ring of both thresholds follows the level that they are compared with.
        for (const auto field : {above_threshold, below_threshold})
            if (auto* knob = thresholds[selected][field == below_threshold]) {
                const auto position = knob->valueToProportionOfLength(juce::jlimit(knob->getMinimum(), knob->getMaximum(), static_cast<double>(levels[selected])));
                knob->getProperties().set(ui::Theme::modulation_low, 0.0);
                knob->getProperties().set(ui::Theme::modulation_high, position);
                knob->repaint();
            }
    }
    void heard(std::size_t signal, std::span<const float> left, std::span<const float> right, unsigned rate) override {
        if (signal < 2) (signal == 0 ? display.before : display.after).hear(left, right, rate);
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions)
            if (!caption.control || caption.control->isVisible())
                ui::text(g, caption.name, caption.area, theme.colors.muted.withMultipliedAlpha(caption.control ? caption.control->getAlpha() : 1.0f), 10.5f,
                         false, juce::Justification::centred);
    }

private:
    static constexpr int width = 1000, gap = 8, row = 122, cell = 88, display_height = 270;
    static constexpr int tabs_y = 33 + display_height + 8 + gap, first = tabs_y + 24 + gap, second = first + row + gap;
    static constexpr int above_x = 344, below_x = above_x + 324 + gap, times = 2 * cell + 4, detector = 366;
    struct Caption { juce::Component* control; juce::String name; juce::Rectangle<int> area; };
    struct Placed { std::size_t index; int band; juce::Component* control; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    BandDisplay display;
    ui::LampButton difference, equal, solo, key;
    std::array<std::unique_ptr<ui::LampButton>, bands> tabs;
    juce::TextButton add_button{"Add"}, split_button{"Split"}, remove_button{"Remove"};
    juce::ComboBox adjusted;
    std::array<juce::TextButton, 4> steps{juce::TextButton{"-"}, juce::TextButton{"+"}, juce::TextButton{"-"}, juce::TextButton{"+"}};
    std::array<std::array<juce::Slider*, 2>, bands> thresholds{};
    std::vector<Placed> placed;
    std::vector<Caption> captions;
    Values saved{}, values{}; // Committed, and as they sound while something moves.
    std::array<float, bands> levels{-100, -100, -100, -100, -100, -100};
    std::size_t selected{}, band_frame{};
    int group{-1}, rested{};
    bool shown{};

    double value(Field field) const { return values[at(selected, field)]; }

    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    juce::Component& place(std::string_view id, juce::Rectangle<int> area) {
        auto& made = host.control(id, ControlLook::standard);
        addChildComponent(made);
        made.setVisible(group < 0);
        made.setBounds(area);
        const auto list = parameters();
        placed.push_back({static_cast<std::size_t>(std::ranges::find(list, id, &ParameterDescriptor::id) - list.begin()), group, &made});
        return made;
    }
    std::string_view name_of(std::size_t band, Field field) const { return parameters()[at(band, field)].id; }
    void knob(std::size_t band, Field field, const juce::String& name, int x, int y) {
        auto& made = place(name_of(band, field), {x + 3, y + 31, cell - 6, 70});
        captions.push_back({&made, name, {x, y + 103, cell, 14}});
        if (field == above_threshold || field == below_threshold) thresholds[band][field == below_threshold] = dynamic_cast<juce::Slider*>(&made);
    }
    void global_knob(std::string_view id, const juce::String& name, int x) {
        captions.push_back({&place(id, {x + 5, second + 31, cell - 14, 70}), name, {x + 2, second + 103, cell - 8, 14}});
    }
    void led(std::size_t band, Field field, const juce::String& name, int x, int y) {
        captions.push_back({&place(name_of(band, field), {x + 12, y + 46, 32, 28}), name, {x, y + 103, 56, 14}});
    }
    void menu(std::size_t band, Field field, const juce::String& name, juce::Rectangle<int> area) {
        captions.push_back({&place(name_of(band, field), area), name, area.translated(0, -15).withHeight(14)});
    }
    void lamp(ui::LampButton& button, juce::Rectangle<int> area, const juce::String& title, std::function<void()> action) {
        button.setBounds(area);
        button.setTitle(title);
        button.onClick = std::move(action);
        addAndMakeVisible(button);
    }

    // One setting of every band at once, with the operation that agents use.
    void adjust_frame(int x) {
        frame(x, second, width - x, row, "Adjust all");
        const auto& operation = *std::ranges::find(host.provider.operations, "adjust-all", &DeviceOperation::id);
        for (const auto& item : operation.arguments.front().choices) adjusted.addItem(juce::String(std::string(item.label)), item.value + 1);
        adjusted.setSelectedId(1, juce::dontSendNotification);
        adjusted.setTitle("Setting of all bands");
        adjusted.setBounds(x + 6, second + 32, width - x - 12, 22);
        addAndMakeVisible(adjusted);
        struct Step { const char* title; double amount, tilt; };
        static constexpr std::array<Step, 4> kinds{{{"Lower all bands", -1, 0}, {"Raise all bands", 1, 0}, {"Tilt to the low bands", 0, -2}, {"Tilt to the high bands", 0, 2}}};
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const auto line = second + 60 + static_cast<int>(i / 2) * 28;
            steps[i].setBounds(i % 2 ? width - 32 : x + 6, line, 26, 22);
            steps[i].setTitle(kinds[i].title);
            steps[i].setTooltip(juce::String(kinds[i].title) + ". One step is 1 dB, or half an octave of time");
            steps[i].onClick = [this, kind = kinds[i]] {
                const auto setting = adjusted.getSelectedId() - 1;
                const auto size = setting == 5 || setting == 6 ? .5 : 1.; // Times change in doublings.
                invoke("adjust-all", {{"setting", static_cast<std::int32_t>(setting)}, {"amount", kind.amount * size}, {"tilt", kind.tilt * size}});
            };
            addAndMakeVisible(steps[i]);
        }
        captions.push_back({nullptr, "Amount", {x + 32, second + 60, width - x - 64, 22}});
        captions.push_back({nullptr, "Tilt", {x + 32, second + 88, width - x - 64, 22}});
    }

    void choose(std::size_t band) {
        const bool changed = std::exchange(selected, band) != band;
        for (const auto& item : placed) if (item.band >= 0) item.control->setVisible(static_cast<std::size_t>(item.band) == selected);
        frames.panels[band_frame].name = "Band " + juce::String(selected + 1);
        frames.repaint();
        // Solo and the key follow the band that is shown.
        if (changed)
            for (const auto& [id, button] : {std::pair<std::string_view, ui::LampButton*>{"solo", &solo}, {"key", &key}})
                if (button->getToggleState()) listen(id, static_cast<std::int32_t>(selected + 1));
        update();
    }
    void update() {
        display.show(values, selected);
        std::size_t used = 0;
        for (std::size_t b = 0; b < bands; ++b) {
            const bool active = values[at(b, on)] != 0;
            used += active;
            tabs[b]->setToggleState(b == selected, juce::dontSendNotification);
            tabs[b]->setAlpha(active ? 1.0f : 0.5f);
        }
        const bool active = value(on) != 0;
        add_button.setEnabled(used < bands);
        split_button.setEnabled(active && used < bands);
        remove_button.setEnabled(active);
        for (const auto& item : placed) {
            if (item.band < 0) continue;
            const bool acts = item.index == at(selected, on) || active;
            const auto field = static_cast<Field>(item.index % fields);
            const bool idle = (field == above_threshold || field == above_ratio) ? value(above_range) == 0
                : (field == below_threshold || field == below_ratio) && value(below_range) == 0;
            item.control->setAlpha(acts && !idle ? 1.0f : 0.4f);
        }
        repaint();
    }

    void split(std::size_t band, double frequency) {
        invoke("split-band", {{"band", static_cast<std::int32_t>(band + 1)}, {"frequency", std::round(frequency)}});
    }
    void remove(std::size_t band) { invoke("remove-band", {{"band", static_cast<std::int32_t>(band + 1)}}); }
    void add_in_largest_gap() {
        std::vector<std::pair<double, double>> used;
        for (std::size_t b = 0; b < bands; ++b) if (values[at(b, on)] != 0) used.emplace_back(values[at(b, low)], values[at(b, high)]);
        std::ranges::sort(used);
        used.emplace_back(highest_edge, highest_edge);
        std::pair<double, double> largest{1, 1};
        auto from = lowest_edge;
        for (const auto& [start, end] : used) {
            if (start / from > largest.second / largest.first) largest = {from, start};
            from = std::max(from, end);
        }
        if (largest.second > largest.first * 1.06) invoke("add-band", {{"low", largest.first}, {"high", largest.second}});
    }

    // --- The host ---
    static ui::DevicePanelHost::Changes changes_of(const Edits& edits) {
        ui::DevicePanelHost::Changes changes;
        for (const auto& [index, amount] : edits) changes.emplace_back(std::string(parameters()[index].id), amount);
        return changes;
    }
    // A movement on the display is heard at once, and the knobs follow it.
    void preview(const Edits& edits) {
        if (host.preview) host.preview(changes_of(edits));
        follow(edits);
    }
    void commit(const Edits& edits) { if (host.write) host.write(changes_of(edits)); }
    void cancel() {
        if (host.preview) host.preview({});
        follow({});
    }
    void follow(const Edits& edits) {
        values = saved;
        for (const auto& [index, amount] : edits) values[index] = amount;
        for (const auto& item : placed)
            if (auto* knob = dynamic_cast<juce::Slider*>(item.control)) knob->setValue(values[item.index], juce::dontSendNotification);
        update();
    }
    void invoke(std::string_view operation, std::vector<DeviceParameter> arguments) {
        if (host.invoke) host.invoke({{operation, std::move(arguments)}});
    }

    void timerCallback() override {
        // Without new readings the sound has stopped, and the bands rest.
        if (++rested == 10) display.move({});
        display.advance(1.f / 30);
    }

    void toggle(std::string_view id, const ui::LampButton& button) { listen(id, !button.getToggleState()); }
    void listen_to_band(std::string_view id, const ui::LampButton& button) {
        listen(id, button.getToggleState() ? std::int32_t{0} : static_cast<std::int32_t>(selected + 1));
    }
    void listen(std::string_view id, const ParameterValue& wanted) {
        if (host.listen) host.listen(id, wanted);
        show_listening();
    }
    void show_listening() {
        const auto active = host.listening ? host.listening() : std::vector<DeviceParameter>{};
        const auto lit = [&](std::string_view id) {
            const auto found = std::ranges::find(active, id, &DeviceParameter::id);
            return found != active.end() && number(found->value) != 0;
        };
        difference.setToggleState(lit("difference"), juce::dontSendNotification);
        equal.setToggleState(lit("equal-loudness"), juce::dontSendNotification);
        solo.setToggleState(lit("solo"), juce::dontSendNotification);
        key.setToggleState(lit("key"), juce::dontSendNotification);
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_multiband_panel(ui::DevicePanelHost host) { return std::make_unique<MultibandPanel>(std::move(host)); }

} // namespace kj::native
