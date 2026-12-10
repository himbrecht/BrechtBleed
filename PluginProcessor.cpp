#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
juce::StringArray modelNames()
{
    juce::StringArray names;
    for (const auto& m : tape::models)
        names.add (m.name);
    return names;
}
} // namespace

// The parameter IDs are what hosts and saved projects refer to: never rename or remove one.
juce::AudioProcessorValueTreeState::ParameterLayout TapeProcessor::createLayout()
{
    using juce::AudioParameterBool;
    using juce::AudioParameterChoice;
    using juce::AudioParameterFloat;
    using juce::ParameterID;

    const juce::NormalisableRange<float> unit (0.0f, 1.0f);

    // 0..1 controls read as percentages, in the GUI and in the host.
    const auto percent = juce::AudioParameterFloatAttributes()
                             .withStringFromValueFunction ([] (float v, int) { return juce::String (juce::roundToInt (v * 100.0f)) + "%"; })
                             .withValueFromStringFunction ([] (const juce::String& s) { return s.getFloatValue() / 100.0f; });
    const auto decibels = juce::AudioParameterFloatAttributes()
                              .withStringFromValueFunction ([] (float v, int) { return juce::String (v > 0.0f ? "+" : "") + juce::String (v, 1) + " dB"; })
                              .withValueFromStringFunction ([] (const juce::String& s) { return s.getFloatValue(); });

    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "model", 1 }, "Model", modelNames(), 1));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "saturate", 1 }, "Saturate", unit, 0.3f, percent));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "wow", 1 }, "Wow", unit, 0.25f, percent));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "flutter", 1 }, "Flutter", unit, 0.25f, percent));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "failure", 1 }, "Failure", unit, 0.1f, percent));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "blend", 1 }, "Blend", unit, 0.75f, percent));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "noise", 1 }, "Noise",
                                                        juce::StringArray { "Off", "Hiss", "Hiss + Hum" }, 0));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "hot", 1 }, "Hot", false));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "cyber", 1 }, "Cyber", false));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "spread", 1 }, "Spread", false));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "match", 1 }, "Match", true));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "quality", 1 }, "Quality",
                                                        juce::StringArray { "Standard", "High 2x", "Ultra 4x" }, 0));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "hysteresis", 1 }, "Hysteresis", false));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { "bypass", 1 }, "Bypass", false));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "output", 1 }, "Output",
                                                       juce::NormalisableRange<float> (-12.0f, 12.0f, 0.1f), 0.0f, decibels));
    return layout;
}

TapeProcessor::TapeProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", createLayout())
{
    model = apvts.getRawParameterValue ("model");
    saturate = apvts.getRawParameterValue ("saturate");
    wow = apvts.getRawParameterValue ("wow");
    flutter = apvts.getRawParameterValue ("flutter");
    failure = apvts.getRawParameterValue ("failure");
    blend = apvts.getRawParameterValue ("blend");
    output = apvts.getRawParameterValue ("output");
    noise = apvts.getRawParameterValue ("noise");
    hot = apvts.getRawParameterValue ("hot");
    cyber = apvts.getRawParameterValue ("cyber");
    spread = apvts.getRawParameterValue ("spread");
    bypass = apvts.getRawParameterValue ("bypass");
    match = apvts.getRawParameterValue ("match");
    quality = apvts.getRawParameterValue ("quality");
    hysteresis = apvts.getRawParameterValue ("hysteresis");
}

void TapeProcessor::prepareToPlay (double sampleRate, int)
{
    engine.prepare (sampleRate);
}

// Mono in / mono out or stereo in / stereo out.
bool TapeProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& out = layouts.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo())
           && out == layouts.getMainInputChannelSet();
}

void TapeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals; // filter tails decaying towards zero must not hit slow denormal maths

    for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c)
        buffer.clear (c, 0, buffer.getNumSamples());

    // Snapshot the parameters once per block; the engine smooths them per sample.
    tape::Params p;
    p.model = (int) model->load();
    p.saturate = saturate->load();
    p.wow = wow->load();
    p.flutter = flutter->load();
    p.failure = failure->load();
    p.blend = blend->load();
    p.outputDb = output->load();
    p.noise = (int) noise->load();
    p.hot = hot->load() > 0.5f;
    p.cyber = cyber->load() > 0.5f;
    p.spread = spread->load() > 0.5f;
    p.bypass = bypass->load() > 0.5f;
    p.match = match->load() > 0.5f;
    p.quality = (int) quality->load();
    p.hysteresis = hysteresis->load() > 0.5f;

    const bool scope = scopeActive.load (std::memory_order_relaxed);
    const int scopeChannels = juce::jmin (getTotalNumInputChannels(), buffer.getNumChannels());
    if (scope)
        inScope.push (buffer.getArrayOfReadPointers(), scopeChannels, buffer.getNumSamples());

    engine.process (buffer, p);

    if (scope)
        outScope.push (buffer.getArrayOfReadPointers(), scopeChannels, buffer.getNumSamples());
}

juce::AudioProcessorEditor* TapeProcessor::createEditor()
{
    return new TapeEditor (*this);
}

// Session save / recall: the whole parameter tree as XML.
void TapeProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    if (auto xml = apvts.copyState().createXml())
        copyXmlToBinary (*xml, destData);
}

void TapeProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new TapeProcessor();
}
