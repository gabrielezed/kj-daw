#include <juce_audio_processors/juce_audio_processors.h>

namespace {
// A deterministic stereo insert: a gain stage with one automatable parameter and an editor.
class GainFixture final : public juce::AudioProcessor {
public:
    GainFixture()
        : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                          .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
        addParameter(gain = new juce::AudioParameterFloat({"gain", 1}, "Gain", 0.0f, 1.0f, 0.5f));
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
        audio.applyGain(gain->get());
    }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor(*this); }
    void getStateInformation(juce::MemoryBlock& destination) override {
        juce::MemoryOutputStream state(destination, false);
        state.writeFloat(gain->get());
    }
    void setStateInformation(const void* data, int bytes) override {
        if (bytes != 4) return;
        juce::MemoryInputStream state(data, 4, false);
        gain->setValueNotifyingHost(std::clamp(state.readFloat(), 0.0f, 1.0f));
    }

private:
    juce::AudioParameterFloat* gain{};
};
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new GainFixture(); }
