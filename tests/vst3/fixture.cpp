#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <cmath>
#include <windows.h>

namespace {
class Fixture final : public juce::AudioProcessor {
public:
    Fixture() : AudioProcessor(BusesProperties().withOutput("Stereo", juce::AudioChannelSet::stereo(), true)) {
        addParameter(level = new juce::AudioParameterFloat({"level", 1}, "Level", 0.0f, 1.0f, 0.25f));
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
        return layout.inputBuses.isEmpty() && layout.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void processBlock(juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override {
        audio.clear();
        int cursor = 0;
        const auto fill = [&](int end) {
            for (; cursor < end; ++cursor) {
                if (!held) continue;
                audio.setSample(0, cursor, level->get());
                audio.setSample(1, cursor, -level->get() * 0.5f);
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
    juce::AudioProcessorEditor* createEditor() override { return new Surface(*this); }

    void getStateInformation(juce::MemoryBlock& destination) override {
        // A 12 KiB real component state checks the previous 8 KiB project limit.
        juce::MemoryOutputStream state(destination, false);
        state.writeFloat(level->get());
        state.writeRepeatedByte(static_cast<char>(0x5a), 12 * 1024);
    }

    void setStateInformation(const void* data, int bytes) override {
        if (bytes != 12 * 1024 + 4) return;
        juce::MemoryInputStream state(data, static_cast<std::size_t>(bytes), false);
        const auto incoming = state.readFloat();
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
            setSize(440, 130);
            startTimerHz(30);
        }

        void resized() override { slider.setBounds(getLocalBounds().reduced(18)); }

    private:
        void timerCallback() override {
            const auto* peer = getPeer();
            if (!peer || !IsWindowVisible(static_cast<HWND>(peer->getNativeHandle()))) return;
            // Deliberately drive the original slider from its own editor thread
            // after ABI attachment. Ordinary mouse interaction still uses the same slider.
            if (GetPropW(static_cast<HWND>(peer->getNativeHandle()), L"KJ ABI fixture: edit level") == nullptr) return;
            RemovePropW(static_cast<HWND>(peer->getNativeHandle()), L"KJ ABI fixture: edit level");
            fixture.level->beginChangeGesture();
            slider.setValue(0.75, juce::sendNotificationSync);
            fixture.level->endChangeGesture();
            stopTimer();
        }

        Fixture& fixture;
        juce::Slider slider;
    };

    juce::AudioParameterFloat* level{};
    bool held{};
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
