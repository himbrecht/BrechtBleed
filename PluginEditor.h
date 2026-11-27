#pragma once

#include <juce_audio_utils/juce_audio_utils.h>
#include "PluginProcessor.h"

class TapeEditor : public juce::AudioProcessorEditor
{
public:
    explicit TapeEditor (TapeProcessor&);
    ~TapeEditor() override;

    void resized() override;

private:
    class Content;
    std::unique_ptr<Content> content;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TapeEditor)
};
