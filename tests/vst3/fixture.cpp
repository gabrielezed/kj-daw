#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <cmath>
#include <windows.h>
#include "editor_fault.hpp"

namespace {
struct Level final : juce::AudioParameterFloat {
    Level() : AudioParameterFloat({"level", 1}, "Level", 0.0f, 1.0f, 0.25f) {}
    juce::String getName(int) const override { return renamed ? "Changed" : "Level"; }
    bool renamed{};
};

class Fixture final : public juce::AudioProcessor {
public:
    explicit Fixture(int count = 2045, int padding = 240 * 1024, bool mono = false) : AudioProcessor(BusesProperties().withOutput("Stereo", mono ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo(), true)), padding(padding), mono(mono) {
        // The live recovery test arms one process call. Replacements inherit
        // the committed preset but the auto-reset event has been consumed.
        if (std::wcsstr(GetCommandLineW(), L" --vst3-processor-child ")) {
            const auto prefix = juce::SystemStats::getEnvironmentVariable("KJ_TEST_FX_EVENT", {});
            if (prefix.isNotEmpty()) {
                crash = OpenEventW(SYNCHRONIZE, FALSE, (prefix + "SynthCrash").toWideCharPointer());
                hang = OpenEventW(SYNCHRONIZE, FALSE, (prefix + "SynthHang").toWideCharPointer());
            }
        }
        addParameter(level = new Level);
        addParameter(soft = new juce::AudioParameterBool({"soft", 1}, "Soft", false));
        for (int i = 0; i < count; ++i)
            addParameter(new juce::AudioParameterFloat({"macro" + juce::String(i), 1}, "Macro " + juce::String(i), 0.f, 1.f, 0.f));
    }

    ~Fixture() override {
        if (crash) CloseHandle(crash);
        if (hang) CloseHandle(hang);
    }
    const juce::String getName() const override { return "KJ ABI Instrument"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}
    void prepareToPlay(double, int) override { held = false; }
    void releaseResources() override { held = false; }
    bool isBusesLayoutSupported(const BusesLayout& layout) const override {
        return layout.inputBuses.isEmpty() && layout.getMainOutputChannelSet() == (mono ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
    }

    void processBlock(juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override {
        if (audio.getNumSamples() > 1) kj::test::editor_fault(L"monitor");
        if (crash && WaitForSingleObject(crash, 0) == WAIT_OBJECT_0) TerminateProcess(GetCurrentProcess(), 71);
        if (hang && WaitForSingleObject(hang, 0) == WAIT_OBJECT_0) Sleep(INFINITE);
        audio.clear();
        int cursor = 0;
        const auto fill = [&](int end) {
            for (; cursor < end; ++cursor) {
                if (!held) continue;
                const auto value = level->get() * (soft->get() ? 0.5f : 1.f) * trim;
                audio.setSample(0, cursor, value);
                if (!mono) audio.setSample(1, cursor, -value * 0.5f);
            }
        };
        for (const auto& event : midi) {
            fill(event.samplePosition);
            const auto message = event.getMessage();
            if (message.isNoteOn()) held = true;
            if (message.isNoteOff()) held = false;
        }
        fill(audio.getNumSamples());
    }

    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override {
        kj::test::editor_fault(L"create");
        return new Surface(*this);
    }

    void getStateInformation(juce::MemoryBlock& destination) override {
        kj::test::editor_fault(L"capture");
        juce::MemoryOutputStream state(destination, false);
        state.writeFloat(level->get());
        state.writeBool(soft->get());
        state.writeFloat(trim);
        for (int i = 2; i < getParameters().size(); ++i) state.writeFloat(getParameters()[i]->getValue());
        state.writeRepeatedByte(static_cast<char>(0x5a), padding + (fail_capture ? 32768 : 0));
    }

    void setStateInformation(const void* data, int bytes) override {
        if (bytes != padding + 9 + (getParameters().size() - 2) * 4) return;
        juce::MemoryInputStream state(data, static_cast<std::size_t>(bytes), false);
        const auto incoming = state.readFloat();
        soft->setValueNotifyingHost(state.readBool() ? 1.f : 0.f);
        trim = state.readFloat();
        for (int i = 2; i < getParameters().size(); ++i) getParameters()[i]->setValueNotifyingHost(state.readFloat());
        if (std::isfinite(incoming)) level->setValueNotifyingHost(std::clamp(incoming, 0.0f, 1.0f));
    }

private:
    struct Surface final : juce::AudioProcessorEditor, private juce::Timer {
        explicit Surface(Fixture& fixture) : AudioProcessorEditor(fixture), fixture(fixture) {
            addAndMakeVisible(slider);
            slider.setName("Fixture output level");
            slider.setSliderStyle(juce::Slider::LinearHorizontal);
            slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            slider.setRange(0, 1, 0.01);
            slider.setValue(fixture.level->get(), juce::dontSendNotification);
            slider.onDragStart = [&fixture] { fixture.level->beginChangeGesture(); };
            slider.onValueChange = [this, &fixture] {
                fixture.level->setValueNotifyingHost(static_cast<float>(slider.getValue()));
            };
            slider.onDragEnd = [&fixture] { fixture.level->endChangeGesture(); };
            addAndMakeVisible(preset);
            preset.onClick = [this] {
                this->fixture.trim = 0.8f;
                this->fixture.soft->setValueNotifyingHost(1.f);
                slider.setValue(0.5, juce::sendNotificationSync);
                setSize(480, 160);
            };
            setSize(440, 130);
            startTimerHz(30);
        }

        ~Surface() override { kj::test::editor_fault(L"close"); }
        void resized() override { auto area = getLocalBounds().reduced(18); preset.setBounds(area.removeFromBottom(28)); slider.setBounds(area); }

    private:
        void timerCallback() override {
            kj::test::editor_fault(L"idle");
            const auto* peer = getPeer();
            if (!peer || !IsWindowVisible(static_cast<HWND>(peer->getNativeHandle()))) return;
            // Deliberately drive the original slider from its own editor thread
            // after ABI attachment. Ordinary mouse interaction still uses the same slider.
            const auto handle = static_cast<HWND>(peer->getNativeHandle());
            const auto action = reinterpret_cast<UINT_PTR>(RemovePropW(handle, L"KJ ABI fixture: edit level"));
            if (action == 1) {
                fixture.level->beginChangeGesture();
                kj::test::editor_fault(L"gesture");
                for (int i = 21; i <= 75; ++i) slider.setValue(i / 100.0, juce::sendNotificationSync);
            }
            if (action == 2) fixture.level->endChangeGesture();
            if (action == 10) MessageBoxW(handle, L"Nested fixture loop", L"KJ fixture modal", MB_OK);
            if (action == 3) preset.onClick();
            if (action == 4) fixture.trim = 0.4f; // deliberately silent opaque change
            if (action == 6) fixture.fail_capture = true;
            if (action == 7) slider.setValue(0.2, juce::sendNotificationSync);
            if (action == 8) {
                fixture.level->renamed = true;
                fixture.updateHostDisplay(ChangeDetails{}.withParameterInfoChanged(true));
            }
            if (action == 11) { // What a plug-in does when it opens: its own data changes and it asks for a save.
                fixture.trim = 0.6f;
                fixture.updateHostDisplay(ChangeDetails{}.withNonParameterStateChanged(true));
            }
            if (action == 9) fixture.setLatencySamples(32);
            if (action == 5) {
                kj::test::editor_fault(L"preview");
                slider.setValue(0.9, juce::sendNotificationSync);
            }
        }

        Fixture& fixture;
        juce::Slider slider;
        juce::TextButton preset{"Soft preset"};
    };

    HANDLE crash{}, hang{};
    Level* level{};
    juce::AudioParameterBool* soft{};
    int padding;
    bool mono;
    float trim{1.f};
    bool held{}, fail_capture{};
};
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    // Fault cases are enabled only by copies made inside the disposable test output.
    HMODULE module{};
    std::array<wchar_t, 32768> path{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&createPluginFilter), &module) &&
        GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()))) {
        const auto name = juce::File(path.data()).getFileNameWithoutExtension();
        if (name == "kj-abi-mono") return new Fixture(1, 16, true);
        if (name == "kj-abi-huge") return new Fixture(1, 260 * 1024);
        if (name == "kj-abi-many") return new Fixture(2100, 16);
        if (name == "kj-abi-crash") TerminateProcess(GetCurrentProcess(), 77);
        if (name == "kj-abi-timeout") Sleep(30'000);
        if (name == "kj-abi-malformed") {
            constexpr char invalid[] = "<!invalid>";
            DWORD written{};
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), invalid, sizeof(invalid) - 1, &written, nullptr);
        }
    }
    return new Fixture();
}
