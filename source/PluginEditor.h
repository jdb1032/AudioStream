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

    void updateRelayUI();
    void toggleRelay();
    void copyShareUrl();

    juce::String buildShareUrl() const; // combines publicUrl (or local fallback) + session ID

    //==============================================================================
    PluginProcessor& processorRef;

    // ── Local streaming ────────────────────────────────────────────────────────
    juce::TextEditor streamNameField;     // editable stream name; locked while streaming
    juce::TextEditor streamPasscodeField; // optional 4-6 char passcode; locked while streaming
    juce::TextButton streamBtn;           // "Start Streaming" / "Stop Streaming"
    juce::Label      urlLabel;            // local listener URL
    juce::TextButton copyBtn;             // copies local URL to clipboard
    juce::Label      statusLabel;         // local client count / stopped text

    // ── Cloud relay ────────────────────────────────────────────────────────────
    juce::Label      relayHeaderLabel;     // "CLOUD RELAY" section heading
    juce::TextEditor relayUrlField;        // plugin→relay connection URL (ws://localhost:9000)
    juce::TextButton relayConnectBtn;      // "Connect" / "Connecting..." / "Disconnect"
    juce::TextEditor publicUrlField;       // optional cloudflared/VPS public URL for sharing
    juce::Label      shareUrlLabel;        // full shareable listener URL
    juce::TextButton shareUrlCopyBtn;      // copies shareable URL to clipboard
    juce::Label      relayStatusLabel;     // connection state text

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginEditor)
};
