#include "test_provider.hpp"
#include "affine.hpp"

#include "core/LiveSession.hpp"
#include "workspace/Workspace.hpp"
#include "inspector/InstrumentEditor.hpp"
#include "transport/Transport.hpp"
#include <kj/composition.hpp>
#include <chrono>
#include <iostream>
#include <kj/wave_export.hpp>
#include <future>
#include <fstream>

void kj::ui::Workspace::verify_export_close(Project project, WaveDestination target) {
    state.replace(std::move(project));
    start_wave_export(std::move(target), true, false);
}

namespace {
using namespace kj;
using namespace kj::ui;
using namespace std::chrono_literals;

DeviceCatalog make_test_catalog(bool memory) {
    const auto production = make_application_devices();
    const auto native = production.instruments();
    std::vector providers(native.begin(), native.end());
    providers.push_back(&kj::test::pulse_fixture());
    if (memory) {
        providers.push_back(&test::memory_fixture());
        providers.push_back(&test::affine_fixture());
    }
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
    // The catalog's instruments plus the audio-only choice (UX-003).
    require(selector && selector->getNumItems() == static_cast<int>(state.devices.instruments().size()) + 1,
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
    selector->setText("Memory", juce::sendNotificationSync);
    auto* level = control<juce::Slider>(editor, "Memory level");
    require(level != nullptr, "Missing retained provider control");
    level->setValue(0.35, juce::sendNotificationSync);
    const auto& memory = state.view.project->tracks.front().instrument;
    require(memory.type == "test.memory" && std::abs(std::get<double>(*device_value(memory, "level")) - 0.35) < 1e-6,
            "Retained parameter edit failed");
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

void probe(const DeviceCatalog& catalog, const juce::File& directory) {
    using Clock = std::chrono::steady_clock;
    const auto micros = [](auto start) {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
    };
    const auto path = std::filesystem::path(directory.getFullPathName().toWideCharPointer());
    std::ofstream log(path / "processor.txt");
    auto source = std::make_shared<Project>("Memory", 120'000, 4,
        std::vector<Track>{{{1}, "Instrument", {{{2}, "Phrase", {}, {960}, {1}}}, catalog.defaults("test.memory")}},
        std::vector<MidiSource>{{{1}, "Phrase", {960}, {{{3}, {{}, {960}, 69, 100}}}}}, 2);
    for (int i = 1; i < 80; ++i)
        source->tracks.front().clips.push_back({{source->next_id++}, "Repeat", {960 * i}, {960}, {1}});
    {
        Transport transport(catalog, true);
        require(transport.open(), "No audio endpoint");
        log << transport.device_text().toStdString() << std::endl;
        const auto wait_ready = [&] {
            auto start = Clock::now();
            do {
                transport.update(source);
                if (transport.plan_ready()) return micros(start);
                juce::Thread::sleep(1);
            } while (Clock::now() - start < 3s);
            throw std::runtime_error("No prepared plan");
        };
        test::stall = true;
        transport.update(source);
        for (int i = 0; i < 500 && !test::entered; ++i) juce::Thread::sleep(1);
        source = std::make_shared<Project>(*source);
        source->tracks.front().instrument.parameters.front().value = 0.3;
        transport.update(source);
        test::stall = false;
        require(test::entered, "Worker failed to reach preparation");
        log << "prepare us " << wait_ready() << std::endl;
        for (int i = 0; i < 500 && !test::destroyed; ++i) juce::Thread::sleep(1);
        require(test::created == 2 && test::destroyed == 1, "Stale plan survived");
        transport.toggle(source);
        require(transport.running(), "Could not start");
        juce::Thread::sleep(500);
        auto job = std::async(std::launch::async, [source, &catalog, path] {
            ExportControl control;
            auto start = Clock::now();
            const auto result = kj::export_wave(*source, {48000, {}, true}, catalog,
                select_wave_destination(path / "memory.wav"), false, control);
            if (result.frames != 1920008 || result.sounding_occurrences != 80)
                throw std::runtime_error("Incorrect streamed length");
            return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        });
        source = std::make_shared<Project>(*source);
        source->tracks.front().mix.pan = 300;
        auto start = Clock::now();
        transport.update(source);
        log << "mix us " << micros(start) << std::endl;
        require(transport.plan_ready(), "Mix rebuilt processor");
        const auto schedule = transport.schedule_count();
        source = std::make_shared<Project>(*source);
        const GroupId bus{source->next_id++};
        source->groups.push_back({bus, "Shared", -600});
        source->tracks.front().output = bus;
        transport.update(source);
        juce::Thread::sleep(120);
        const auto level = transport.meter({}, bus).peak;
        require(transport.running() && transport.schedule_count() == schedule && level.left > 0,
                "Routing replaced the retained lease or lost group telemetry");
        log << "routed peak " << level.left << " " << level.right << std::endl;
        source = std::make_shared<Project>(*source);
        source->groups.front().gain = -1200;
        source->tracks.front().send = bus;
        source->tracks.front().send_gain = -600;
        transport.update(source);
        require(transport.plan_ready() && transport.schedule_count() == schedule, "Group edit rebuilt processor");
        log << "export us " << job.get() << std::endl;
        require(test::created == 3, "Incorrect instance count");
        juce::Thread::sleep(500);
        source = std::make_shared<Project>(*source);
        source->sources.front().notes.front().data.pitch = 70;
        test::stall = true;
        start = Clock::now();
        transport.update(source);
        log << "submit us " << micros(start) << std::endl;
        const auto position = transport.position();
        juce::Thread::sleep(200);
        test::stall = false;
        require(transport.position() > position, "Transport stalled while preparing a replacement");
        wait_ready();
        log << "replaced us " << micros(start) << std::endl;
        start = Clock::now();
        while (test::destroyed < 3 && Clock::now() - start < 1s) {
            transport.collect();
            std::this_thread::yield();
        }
        require(test::destroyed == 3, "Old plan was not retired");
        log << "retirement observation us " << micros(start) << std::endl;
        transport.seek({0});
        juce::Thread::sleep(12000);
        transport.stop();
        log << transport.profile().toStdString() << std::endl;
        require(transport.observed_signal(), "No live signal");
    }
    log << "created " << test::created << " destroyed " << test::destroyed << std::endl;
    require(test::created == test::destroyed && !test::callback_destructions, "Unsafe retirement");
}

#include "lifecycle.hpp"

class FixtureApplication final : public juce::JUCEApplication {
    std::unique_ptr<LifecycleRun> run;
public:
    const juce::String getApplicationName() override { return "KJ Provider Verification"; }
    const juce::String getApplicationVersion() override { return "1"; }
    void initialise(const juce::String& command) override {
        auto args = juce::StringArray::fromTokens(command, true);
        try {
            require(args.size() == 2, "Expected mode and isolated destination");
            const auto directory = juce::File::getCurrentWorkingDirectory().getChildFile(args[1].unquoted());
            require(directory.createDirectory().wasOk(), "Cannot create isolated directory");
            if (args[0] == "--workspace-close" || args[0] == "--owner-close" || args[0] == "--hang" || args[0] == "--serve-retained" ||
                args[0] == "--dense" || args[0] == "--lifecycle" || args[0] == "--queued-close" ||
                args[0] == "--idle-close" || args[0] == "--failed-close" || args[0] == "--retire-close") {
                run = std::make_unique<LifecycleRun>(args[0], directory);
                return;
            }
            auto catalog = make_test_catalog(args[0] != "--serve");
            // Stress discovery only in the isolated provider server.
            const std::string escaped(160, '"');
            std::vector<std::string> ids;
            std::vector<ParameterDescriptor> fields;
            // Close to the discovery budget, with room for the instruments KJ registers itself.
            constexpr int stress_fields = 460;
            if (args[0] == "--serve") {
                ids.reserve(stress_fields);
                for (int i = 0; i < stress_fields; ++i) {
                    ids.push_back("parameter" + std::to_string(i));
                    fields.push_back({ids.back(), escaped, escaped, ParameterKind::continuous, 0, 1, 0, 0.0});
                }
                for (const auto id : {"test.first", "test.second", "test.third"}) {
                    auto extra = std::make_shared<InstrumentProvider>(test::pulse_fixture());
                    extra->id = extra->name = id;
                    extra->parameters = fields;
                    extra->sparse_parameters = true;
                    catalog.admit(extra);
                }
            }
            WorkspaceState state(catalog);
            Project fixture{"Provider Verification", 120'000, 4,
                {{{1}, "Instrument track", {{{2}, "Phrase", {}, {960}, {1}}}, catalog.defaults(catalog.default_type())}},
                {{{1}, "Phrase", {960}, {{{3}, {{}, {960}, 69, 100}}}}}, 2};
            state.replace(std::move(fixture));
            if (args[0] == "--verify-ui") verify_editor(state, directory);
            else if (args[0] == "--verify-retained") probe(catalog, directory);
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
    void shutdown() override { run.reset(); }
};
}

START_JUCE_APPLICATION(FixtureApplication)
