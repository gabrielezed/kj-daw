#include <juce_audio_processors/juce_audio_processors.h>
#include <windows.h>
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
        }
        addParameter(gain = new juce::AudioParameterFloat({"gain", 1}, "Gain", 0.0f, 1.0f, 0.5f));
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
        if (crash && WaitForSingleObject(crash, 0) == WAIT_OBJECT_0) TerminateProcess(GetCurrentProcess(), 71);
        if (hang && WaitForSingleObject(hang, 0) == WAIT_OBJECT_0) Sleep(INFINITE);
        if (warmup > 0) --warmup;
        else if (fault == 1) TerminateProcess(GetCurrentProcess(), 71);
        else if (fault == 2) Sleep(INFINITE);
        if (fault == 3) {
            fault = 0;
            Sleep(100);
        }
        audio.applyGain(gain->get());
    }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override {
        if (fault == 5) TerminateProcess(GetCurrentProcess(), 75);
        return new juce::GenericAudioProcessorEditor(*this);
    }
    void getStateInformation(juce::MemoryBlock& destination) override {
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
    HANDLE crash{}, hang{};
    int fault{}, warmup{};
    juce::AudioParameterFloat* gain{};
};
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new GainFixture(); }
