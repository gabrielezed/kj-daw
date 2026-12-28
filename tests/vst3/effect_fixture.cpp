#include <juce_audio_processors/juce_audio_processors.h>
#include <windows.h>
#include "editor_fault.hpp"
#include <cwchar>

namespace {
// A deterministic stereo insert: a gain stage with one automatable parameter and an editor.
class GainFixture final : public juce::AudioProcessor {
public:
    GainFixture()
        : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                          .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
        // Verification only. A one-shot event belongs to this desktop test run.
        // The replacement reads the same preset but receives no fault trigger.
        if (std::wcsstr(GetCommandLineW(), L" --vst3-processor-child ")) {
            const auto prefix = juce::SystemStats::getEnvironmentVariable("KJ_TEST_FX_EVENT", {});
            if (prefix.isNotEmpty()) {
                crash = OpenEventW(SYNCHRONIZE, FALSE, (prefix + "Crash").toWideCharPointer());
                hang = OpenEventW(SYNCHRONIZE, FALSE, (prefix + "Hang").toWideCharPointer());
            }
            busy = juce::SystemStats::getEnvironmentVariable("KJ_TEST_FX_BUSY_US", "0").getIntValue();
        }
        // Shows percent but reads a typed text as the bare value, like plug-ins that never implemented the parser.
        addParameter(gain = new juce::AudioParameterFloat({"gain", 1}, "Gain", {0.0f, 1.0f}, 0.5f,
            juce::AudioParameterFloatAttributes().withLabel("%").withStringFromValueFunction(
                [](float value, int) { return juce::String(value * 100.f, 1); })));
    }

    ~GainFixture() override {
        if (crash) CloseHandle(crash);
        if (hang) CloseHandle(hang);
    }
    const juce::String getName() const override { return "KJ ABI Effect"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layout) const override {
        return layout.getMainInputChannelSet() == juce::AudioChannelSet::stereo() &&
               layout.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }
    void processBlock(juce::AudioBuffer<float>& audio, juce::MidiBuffer&) override {
        if (audio.getNumSamples() > 1) kj::test::editor_fault(L"monitor");
        if (crash && WaitForSingleObject(crash, 0) == WAIT_OBJECT_0) TerminateProcess(GetCurrentProcess(), 71);
        if (hang && WaitForSingleObject(hang, 0) == WAIT_OBJECT_0) Sleep(INFINITE);
        if (warmup > 0) --warmup;
        else if (fault == 1) TerminateProcess(GetCurrentProcess(), 71);
        else if (fault == 2) Sleep(INFINITE);
        if (fault == 3) {
            fault = 0;
            Sleep(100);
        }
        if (busy) { // ADR-103: a deliberately slow device.
            const auto until = juce::Time::getMillisecondCounterHiRes() + busy / 1000.0;
            while (juce::Time::getMillisecondCounterHiRes() < until) {}
        }
        audio.applyGain(gain->get());
    }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override {
        if (fault == 5) TerminateProcess(GetCurrentProcess(), 75);
        kj::test::editor_fault(L"create");
        if (!std::wcsstr(GetCommandLineW(), L" --vst3-editor-child "))
            return new juce::GenericAudioProcessorEditor(*this);
        return new Surface(*this);
    }
    void getStateInformation(juce::MemoryBlock& destination) override {
        kj::test::editor_fault(L"capture");
        juce::MemoryOutputStream state(destination, false);
        state.writeFloat(gain->get());
    }
    void setStateInformation(const void* data, int bytes) override {
        if (bytes != 4) return;
        juce::MemoryInputStream state(data, 4, false);
        const auto value = std::clamp(state.readFloat(), 0.0f, 1.0f);
        // Only a disposable isolation child arms the five fixture presets (JUCE rounds to hundredths).
        if (std::wcsstr(GetCommandLineW(), L" --isolation-probe-child ") ||
            std::wcsstr(GetCommandLineW(), L" --vst3-processor-child ")) {
            for (int i = 1; i <= 5; ++i)
                if (std::abs(value * 100.f - static_cast<float>(i)) < 0.001f) fault = i;
            if (std::wcsstr(GetCommandLineW(), L" --vst3-processor-child ")) warmup = 2;
            if (fault == 4) TerminateProcess(GetCurrentProcess(), 74);
        }
        gain->setValueNotifyingHost(value);
    }

private:
    struct Surface final : juce::AudioProcessorEditor, private juce::Timer {
        explicit Surface(GainFixture& effect) : AudioProcessorEditor(effect), fixture(effect), controls(effect) {
            addAndMakeVisible(controls);
            setSize(440, 130);
            startTimerHz(30);
        }
        ~Surface() override { kj::test::editor_fault(L"close"); }
        void resized() override { controls.setBounds(getLocalBounds()); }
        void timerCallback() override {
            kj::test::editor_fault(L"idle");
            if (!getPeer()) return;
            const auto action = reinterpret_cast<UINT_PTR>(RemovePropW(
                static_cast<HWND>(getPeer()->getNativeHandle()), L"KJ ABI fixture: edit level"));
            if (action == 1) {
                fixture.gain->beginChangeGesture();
                kj::test::editor_fault(L"gesture");
                fixture.gain->setValueNotifyingHost(0.75f);
            }
            if (action == 2) fixture.gain->endChangeGesture();
            if (action == 3) setSize(540, 190);
        }
        GainFixture& fixture;
        juce::GenericAudioProcessorEditor controls;
    };
    HANDLE crash{}, hang{};
    int fault{}, warmup{}, busy{}; // Microseconds in each block.
    juce::AudioParameterFloat* gain{};
};
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new GainFixture(); }
