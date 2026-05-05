#pragma once

#include "PluginProcessor.h"
#include "BinaryData.h"

//==============================================================================
class PluginEditor : public juce::AudioProcessorEditor,
                     private juce::Timer
{
public:
    explicit PluginEditor (PluginProcessor&);
    ~PluginEditor() override;

    //==============================================================================
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    //==============================================================================
    void timerCallback() override;
    void updateUI();
    void toggleStreaming();
    void copyUrlToClipboard();

    //==============================================================================
    PluginProcessor& processorRef;

    juce::TextButton streamBtn;   // "Start Streaming" / "Stop Streaming"
    juce::Label      urlLabel;    // listener URL
    juce::TextButton copyBtn;     // copies URL to clipboard
    juce::Label      statusLabel; // client count / stopped text

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginEditor)
};
