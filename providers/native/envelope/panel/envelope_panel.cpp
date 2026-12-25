#include "envelope_panel.hpp"

#include "EnvelopeScreen.hpp"
#include "components/LampButton.hpp"
#include "inspector/KeyPanel.hpp"
#include "inspector/NotesPanel.hpp"

namespace kj::native {
namespace {
using namespace envelope_detail;
using ui::ControlLook;

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

class EnvelopePanel final : public ui::DevicePanel {
public:
    explicit EnvelopePanel(ui::DevicePanelHost owner)
        : host(std::move(owner)), theme(host.theme), frames(theme), screen(theme, host.provider.parameters), history(theme),
          listen(theme, "HEAR KEY", "Hear what the trigger hears, after its filters") {
        setTitle("Envelope panel");
        addAndMakeVisible(frames);
        frames.setInterceptsMouseClicks(false, false);
        frame(0, 0, width, second - gap, "Envelope");
        captions.push_back({nullptr, "Shape", {116, 2, 44, 22}});
        place("shape", {162, 2, 96, 22});
        place("play", {270, 2, 96, 22});
        load.setTitle("Load shape");
        load.setTooltip("Replaces the drawn line");
        load.setTextWhenNothingSelected("Load...");
        for (int i = 0; i < 5; ++i) load.addItem(std::array{"Pump", "Pluck", "Swell", "Stutter", "Line"}[static_cast<std::size_t>(i)], i + 1);
        load.onChange = [this] {
            if (const auto chosen = load.getSelectedId()) invoke("load-shape", {{"shape", std::int32_t{chosen - 1}}});
            load.setSelectedId(0, juce::dontSendNotification);
        };
        load.setBounds(270, 2, 96, 22);
        addChildComponent(load);
        listen.setTitle("Listen to key");
        listen.onClick = [this] {
            if (host.listen) host.listen("listen", std::int32_t{listen.getToggleState() ? 0 : 1});
            show_listening();
        };
        listen.setBounds(width - 100, 2, 92, 22);
        addChildComponent(listen);
        addAndMakeVisible(screen);
        screen.setBounds(8, 33, 600, 176);
        addAndMakeVisible(history);
        history.setBounds(616, 33, width - 624, 176);
        captions.push_back({nullptr, "Last 5 seconds", {616, 2, 90, 22}});

        frame(0, second, width, row, "Trigger");
        place("trigger", {12, second + 52, 100, 24});
        for (auto* picker : {host.notes, host.key})
            if (picker) {
                addChildComponent(*picker);
                picker->setBounds(124, second + 14, picker == host.notes ? 220 : 250, ui::KeyPanel::height);
                captions.push_back({picker, "Source", {136, second + 34, picker == host.notes ? 196 : 86, 14}});
            }
        int x = 352;
        for (const auto& [id, name] : {std::pair{"note-low", "Lowest"}, {"note-high", "Highest"}, {"velocity", "Velocity"}}) knob(id, name, std::exchange(x, x + 80), second, 80);
        menu("retrigger", "Retrigger", {x + 12, second + 52, 100, 24});
        x = 382;
        for (const auto& [id, name] : {std::pair{"threshold", "Threshold"}, {"sensitivity", "Sensitivity"}, {"key-low-cut", "Low cut"},
                                       {"key-high-cut", "High cut"}, {"hold-off", "Hold-off"}}) knob(id, name, std::exchange(x, x + 80), second, 80);
        menu("lookahead", "Look-ahead", {x + 12, second + 52, 100, 24});
        menu("rate", "Rate", {136, second + 52, 100, 24});
        knob("gate", "Gate", 260, second, 80);

        frame(0, third, stages, row, "Stages");
        x = 4;
        for (const auto& [id, name] : {std::pair{"attack", "Attack"}, {"hold", "Hold"}, {"decay", "Decay"}, {"sustain", "Sustain"}, {"release", "Release"},
                                       {"attack-curve", "A curve"}, {"decay-curve", "D curve"}, {"release-curve", "R curve"}})
            knob(id, name, std::exchange(x, x + cell), third, cell);
        knob("length", "Length", 4, third, cell);
        menu("length-sync", "Length sync", {4 + cell + 12, third + 52, 100, 24});
        captions.push_back({&place("loop", {4 + cell + 136, third + 46, 32, 28}), "Loop", {4 + cell + 122, third + 103, 60, 14}});

        frame(stages + gap, third, volume_width, row, "Volume");
        volume = &knob("volume", "Amount", stages + gap + (volume_width - cell) / 2, third, cell);
        x = stages + volume_width + 2 * gap;
        frame(x, third, width - x, row, "Filter");
        menu("filter", "Type", {x + 10, third + 52, 88, 24});
        x += 102;
        for (const auto& [id, name] : {std::pair{"cutoff", "Cutoff"}, {"resonance", "Resonance"}, {"filter-amount", "Amount"}}) knob(id, name, std::exchange(x, x + cell), third, cell);

        screen.preview = [this](const EnvelopeScreen::Changes& changes) {
            if (host.preview) host.preview(changes);
            for (const auto& [id, value] : changes)
                for (const auto& item : placed)
                    if (item.descriptor->id == id)
                        if (auto* slider = dynamic_cast<juce::Slider*>(item.control)) slider->setValue(number(value), juce::dontSendNotification);
        };
        screen.commit = [this](const EnvelopeScreen::Changes& changes) { if (host.write) host.write(changes); };
        screen.add = [this](Point point) { invoke("add-point", fields(point)); };
        screen.move = [this](std::size_t index, Point point) {
            auto arguments = fields(point);
            arguments.insert(arguments.begin(), {"index", static_cast<std::int32_t>(index)});
            invoke("move-point", std::move(arguments));
        };
        screen.remove = [this](std::size_t index) { invoke("remove-point", {{"index", static_cast<std::int32_t>(index)}}); };
        setSize(width, third + row);
        frames.setBounds(getLocalBounds());
        show_listening();
    }
    ~EnvelopePanel() override { screen.abandon(); }

    void show(const DeviceState& next) override {
        state = next;
        update();
        show_listening();
    }
    void hear(std::string_view parameter, const ParameterValue& value) override {
        for (auto& item : state.parameters)
            if (item.id == parameter) item.value = value;
        update();
    }
    void measured(std::span<const ReadingFeed::Values> entries) override {
        if (entries.empty()) return;
        level -= 0.4f * static_cast<float>(entries.size());
        for (const auto& values : entries) {
            history.add({values[0], values[1], values[2] > 0});
            level = std::max(level, values[1]);
        }
        screen.place(entries.back()[0] / 100);
        // The outer ring of the threshold follows the level that it is compared with.
        auto& ring = threshold->getProperties();
        ring.set(ui::Theme::modulation_low, 0.0);
        ring.set(ui::Theme::modulation_high, threshold->valueToProportionOfLength(juce::jlimit(threshold->getMinimum(), threshold->getMaximum(), double(level))));
        threshold->repaint();
    }
    void paintOverChildren(juce::Graphics& g) override {
        for (const auto& caption : captions)
            if (!caption.control || caption.control->isVisible())
                ui::text(g, caption.name, caption.area, theme.colors.muted.withMultipliedAlpha(caption.control ? caption.control->getAlpha() : 1.0f), 10.5f,
                         false, juce::Justification::centred);
    }

private:
    static constexpr int width = 1000, gap = 8, row = 122, second = 224, third = second + row + gap, cell = 70, stages = 8 * cell + 8, volume_width = 100;
    struct Caption { juce::Component* control; juce::String name; juce::Rectangle<int> area; };
    struct Placed { const ParameterDescriptor* descriptor; juce::Component* control; };

    ui::DevicePanelHost host;
    ui::Theme& theme;
    ui::ControlPanels frames;
    EnvelopeScreen screen;
    EnvelopeHistory history;
    juce::ComboBox load;
    ui::LampButton listen;
    juce::Slider* threshold{};
    juce::Component* volume{};
    std::vector<Placed> placed;
    std::vector<Caption> captions;
    DeviceState state;
    float level{-100};

    void frame(int x, int y, int w, int h, const juce::String& name) { frames.panels.push_back({{x, y, w, h}, name}); }
    juce::Component& place(std::string_view id, juce::Rectangle<int> area) {
        auto& made = host.control(id, ControlLook::standard);
        addAndMakeVisible(made);
        made.setBounds(area);
        placed.push_back({&*std::ranges::find(host.provider.parameters, id, &ParameterDescriptor::id), &made});
        return made;
    }
    juce::Component& knob(std::string_view id, const juce::String& name, int x, int y, int room) {
        auto& made = place(id, {x + 2, y + 31, room - 4, 70});
        captions.push_back({&made, name, {x, y + 103, room, 14}});
        if (id == "threshold") threshold = dynamic_cast<juce::Slider*>(&made);
        return made;
    }
    void menu(std::string_view id, const juce::String& name, juce::Rectangle<int> area) {
        captions.push_back({&place(id, area), name, area.translated(0, -18).withHeight(14)});
    }
    void invoke(std::string_view operation, std::vector<DeviceParameter> arguments) {
        if (host.invoke) host.invoke({{operation, std::move(arguments)}});
    }
    static std::vector<DeviceParameter> fields(Point point) {
        return {{"time", point.time / 100.}, {"value", point.value / 100.}, {"curve", std::int32_t{point.curve}}};
    }
    double value_of(std::string_view id) const {
        const auto* value = device_value(state, id);
        return value ? number(*value) : 0;
    }
    void show_listening() {
        const auto active = host.listening ? host.listening() : std::vector<DeviceParameter>{};
        const auto found = std::ranges::find(active, "listen", &DeviceParameter::id);
        listen.setToggleState(found != active.end() && number(found->value) != 0, juce::dontSendNotification);
    }
    // Controls of another trigger or shape make room for those that act. Others only fade.
    void update() {
        if (state.parameters.empty()) return;
        const auto trigger = static_cast<int>(value_of("trigger"));
        const bool drawn = value_of("shape") != 0, listens = trigger == 1 || trigger == 2;
        for (const auto& item : placed) {
            bool visible = true, acts = true;
            for (const auto& condition : item.descriptor->active_when) {
                const auto value = value_of(condition.parameter);
                const bool met = std::ranges::any_of(condition.values, [&](std::int32_t allowed) { return value == allowed; });
                (condition.parameter == "trigger" || condition.parameter == "shape" ? visible : acts) &= met;
            }
            if (item.descriptor->id == "play") acts = trigger != 2;
            item.control->setVisible(visible);
            item.control->setAlpha(acts ? 1.0f : 0.4f);
        }
        if (value_of("volume") == 0) volume->setAlpha(0.7f);
        load.setVisible(drawn);
        if (host.notes) host.notes->setVisible(trigger == 0);
        if (host.key) host.key->setVisible(listens);
        listen.setVisible(listens);
        frames.panels[2].name = drawn ? "Line" : "Stages";
        history.listen(listens ? std::optional(static_cast<float>(value_of("threshold"))) : std::nullopt);
        std::map<std::string, double, std::less<>> values;
        for (const auto& item : state.parameters) values.emplace(item.id, number(item.value));
        screen.show(std::move(values), decode_points(state.opaque));
        repaint();
    }
};
} // namespace

std::unique_ptr<ui::DevicePanel> make_envelope_panel(ui::DevicePanelHost host) { return std::make_unique<EnvelopePanel>(std::move(host)); }

} // namespace kj::native
