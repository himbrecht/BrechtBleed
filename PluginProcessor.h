// Plugin wrapper: owns the parameters, hands them to the tape engine once per block, and saves/restores state.
// The audio processing itself lives in TapeEngine.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "TapeEngine.h"
#include "ScopeFifo.h"

class TapeProcessor : public juce::AudioProcessor
{
public:
    TapeProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void reset() override { engine.reset(); } // host transport stop / restart: no stale tails or bad state
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.1; } // the tape delay lines
    // Lets the host's own bypass button drive our Bypass parameter (and its click-free crossfade).
    juce::AudioProcessorParameter* getBypassParameter() const override { return apvts.getParameter ("bypass"); }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts; // parameters, shared with the editor and the host
    tape::Engine engine;                      // public so the editor can read its meters

    // Input and output for the editor's spectrum. Fed only while an editor is open (scopeActive).
    ScopeFifo inScope, outScope;
    std::atomic<bool> scopeActive { false };

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    // Raw parameter values, cached once so the audio thread reads them without any lookups.
    std::atomic<float>* model;
    std::atomic<float>* saturate;
    std::atomic<float>* wow;
    std::atomic<float>* flutter;
    std::atomic<float>* failure;
    std::atomic<float>* blend;
    std::atomic<float>* output;
    std::atomic<float>* noise;
    std::atomic<float>* hot;
    std::atomic<float>* cyber;
    std::atomic<float>* spread;
    std::atomic<float>* bypass;
    std::atomic<float>* match;
    std::atomic<float>* quality;
    std::atomic<float>* hysteresis;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TapeProcessor)
};
