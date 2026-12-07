#include "test_provider.hpp"

#include "core/LiveSession.hpp"
#include "inspector/InstrumentEditor.hpp"
#include "transport/Transport.hpp"
#include <kj/composition.hpp>
#include <chrono>
#include <iostream>

namespace {
using namespace kj;
using namespace kj::ui;
using namespace std::chrono_literals;

DeviceCatalog make_test_catalog() {
    const auto production = make_application_devices();
    const auto native = production.instruments();
    std::vector providers(native.begin(), native.end());
    providers.push_back(&kj::test::pulse_fixture());
    return {providers, production.default_type(), production.historical()};
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Control>
Control* control(juce::Component& parent, const juce::String& title) {
    for (auto* child : parent.getChildren()) {
        if (auto* typed = dynamic_cast<Control*>(child); typed && typed->getTitle() == title) return typed;
        if (auto* nested = control<Control>(*child, title)) return nested;
    }
    return nullptr;
}

void verify_editor(WorkspaceState& state, const juce::File& destination) {
    Theme theme;
    InstrumentEditor editor(state, theme);
    editor.setLookAndFeel(&theme);
    editor.setSize(340, 306);
    editor.show({1});
    auto* selector = control<juce::ComboBox>(editor, "Instrument type");
    require(selector && selector->getNumItems() == static_cast<int>(state.devices.instruments().size()),
            "The generic selector differs from the composed catalog");
    selector->setText("Test Pulse", juce::sendNotificationSync);
    auto* width = control<juce::ComboBox>(editor, "Pulse width");
    auto* amplitude = control<juce::Slider>(editor, "Amplitude");
    auto* bypass = control<juce::ToggleButton>(editor, "Bypass pulse");
    require(width && width->getNumItems() == 3 && amplitude && bypass, "Missing generated controls");
    require(!control<juce::Slider>(editor, "Release"), "The previous provider's fields survived replacement");
    width->setText("Three quarters", juce::sendNotificationSync);
    amplitude->setValue(0.375, juce::sendNotificationSync);
    bypass->setToggleState(true, juce::dontSendNotification);
    bypass->onClick();
    const auto& instrument = state.view.project->tracks.front().instrument;
    require(instrument.type == "test.pulse" && *device_value(instrument, "width") == ParameterValue{std::int32_t{32}} &&
            *device_value(instrument, "amplitude") == ParameterValue{0.375} &&
            *device_value(instrument, "bypass") == ParameterValue{true}, "Editor did not commit typed provider values");
    auto png = destination.getNonexistentChildFile("test-provider-editor", ".png").createOutputStream();
    require(png && juce::PNGImageFormat().writeImageToStream(editor.createComponentSnapshot(editor.getLocalBounds()), *png),
            "Could not capture descriptor-driven editor");
    auto missing = *state.view.project;
    missing.tracks.front().instrument.type = "absent.device";
    state.replace(std::move(missing));
    editor.show({1});
    require(selector->getText() == "Unavailable: absent.device" &&
            !control<juce::Slider>(editor, "Amplitude"), "Unavailable device did not retain an explicit placeholder");
    editor.setLookAndFeel(nullptr);
}

void serve(WorkspaceState& state, Transport& transport, const juce::File& folder) {
    LiveSession live(state, transport);
    live.start();
    require(live.enabled() && folder.getChildFile("ready").create().wasOk(), "Could not start isolated test endpoint");
    const auto deadline = std::chrono::steady_clock::now() + 40s;
    while (std::chrono::steady_clock::now() < deadline) {
        live.tick();
        if (auto pending = live.pending()) live.decide(pending->ticket, true, true);
        if (folder.getChildFile("done").existsAsFile()) {
            live.stop();
            return;
        }
        juce::Thread::sleep(5);
    }
    throw std::runtime_error("Isolated provider endpoint timed out");
}

class FixtureApplication final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return "KJ Provider Verification"; }
    const juce::String getApplicationVersion() override { return "1"; }
    void initialise(const juce::String& command) override {
        auto args = juce::StringArray::fromTokens(command, true);
        try {
            require(args.size() == 2, "Expected mode and isolated destination");
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1].unquoted());
            require(directory.createDirectory().wasOk(), "Cannot create isolated directory");
            const auto catalog = make_test_catalog();
            WorkspaceState state(catalog);
            Project fixture{"Provider Verification", 120'000, 4,
                {{{1}, "Instrument track", {{{2}, "Phrase", {}, {960}, {1}}}, catalog.defaults(catalog.default_type())}},
                {{{1}, "Phrase", {960}, {{{3}, {{}, {960}, 69, 100}}}}}, 2};
            state.replace(std::move(fixture));
            if (args[0] == "--verify-ui") verify_editor(state, directory);
            else if (args[0] == "--serve") {
                Transport transport(catalog, true);
                serve(state, transport, directory);
            } else throw std::runtime_error("Unknown isolated verification mode");
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            setApplicationReturnValue(1);
        }
        quit();
    }
    void shutdown() override {}
};
}

START_JUCE_APPLICATION(FixtureApplication)
